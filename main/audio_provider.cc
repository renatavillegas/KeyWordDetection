/* Copyright 2019 The TensorFlow Authors. All Rights Reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
==============================================================================*/

#include "audio_provider.h"

#include <cstdlib>
#include <cstring>

// FreeRTOS.h must be included before some of the following dependencies.
// Solves b/150260343.
// clang-format off
#include "freertos/FreeRTOS.h"
// clang-format on

#include "driver/i2s_pdm.h"
#include "driver/i2s_common.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "ringbuf.h"
#include "micro_model_settings.h"

// helpers used by the test/inference utility below
#include "model.h"
#include "micro_features_generator.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_log.h"
#include "tensorflow/lite/core/c/common.h"

using namespace std;

// for c2 and c3, I2S support was added from IDF v4.4 onwards
#define NO_I2S_SUPPORT CONFIG_IDF_TARGET_ESP32C2 || \
                          (CONFIG_IDF_TARGET_ESP32C3 \
                          && (ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(4, 4, 0)))

static const char* TAG = "TF_LITE_AUDIO_PROVIDER";
/* ringbuffer to hold the incoming audio data */
ringbuf_t* g_audio_capture_buffer;
volatile int32_t g_latest_audio_timestamp = 0;
/* model requires 20ms new data from g_audio_capture_buffer and 10ms old data
 * each time , storing old data in the histrory buffer , {
 * history_samples_to_keep = 10 * 16 } */
constexpr int32_t history_samples_to_keep =
    ((kFeatureDurationMs - kFeatureStrideMs) *
     (kAudioSampleFrequency / 1000));
/* new samples to get each time from ringbuffer, { new_samples_to_get =  20 * 16
 * } */
constexpr int32_t new_samples_to_get =
    (kFeatureStrideMs * (kAudioSampleFrequency / 1000));

const int32_t kAudioCaptureBufferSize = 40000;
const int32_t i2s_bytes_to_read = 3200;

namespace {
int16_t g_audio_output_buffer[kMaxAudioSampleSize * 32];
bool g_is_audio_initialized = false;
int16_t g_history_buffer[history_samples_to_keep];

#if !NO_I2S_SUPPORT
uint8_t g_i2s_read_buffer[i2s_bytes_to_read] = {};
i2s_chan_handle_t g_i2s_rx_handle = nullptr;
#endif
}  // namespace

#if NO_I2S_SUPPORT
  // nothing to be done here
#else
static void i2s_init(void) {
  // Allocate a new I2S RX channel (PDM mode)
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  
  // Select an appropriate I2S channel for the target
#if CONFIG_IDF_TARGET_ESP32
  chan_cfg.id = I2S_NUM_1;  // for esp32-eye
#else
  chan_cfg.id = I2S_NUM_0;  // for esp32-s3-eye
#endif
  
  ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, nullptr, &g_i2s_rx_handle));
  
  // Configure PDM RX mode with PCM format conversion (if supported by hardware)
  i2s_pdm_rx_config_t pdm_rx_cfg = {
    .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(kAudioSampleFrequency),
    // Use PCM format (hardware PDM-to-PCM converter)
    .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = {
#if CONFIG_IDF_TARGET_ESP32
        .clk = GPIO_NUM_26,   // PDM CLK pin for ESP32-eye
        .din = GPIO_NUM_33,   // PDM DIN pin for ESP32-eye
#else
        .clk = GPIO_NUM_42,   // Adjust according to your ESP32-S3-Eye pinout
        .din = GPIO_NUM_41,   // Adjust according to your ESP32-S3-Eye pinout
#endif
        .invert_flags = {
            .clk_inv = false,
        },
    },
  };
  
  // Initialize I2S RX channel to PDM mode
  ESP_ERROR_CHECK(i2s_channel_init_pdm_rx_mode(g_i2s_rx_handle, &pdm_rx_cfg));
  
  // Enable the RX channel
  ESP_ERROR_CHECK(i2s_channel_enable(g_i2s_rx_handle));
  
  ESP_LOGI(TAG, "I2S initialized successfully in PDM RX mode");
}
#endif

static void CaptureSamples(void* arg) {
#if NO_I2S_SUPPORT
  ESP_LOGE(TAG, "i2s support not available on C3 chip for IDF < 4.4.0");
#else
  i2s_init();
  while (1) {
    /* read samples from I2S PDM RX via DMA */
    size_t bytes_read = 0;
    esp_err_t ret = i2s_channel_read(g_i2s_rx_handle, 
                                      (void*)g_i2s_read_buffer, 
                                      i2s_bytes_to_read,
                                      &bytes_read, 
                                      pdMS_TO_TICKS(100));

    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "Error in I2S read: %s", esp_err_to_name(ret));
      continue;
    }

    if (bytes_read <= 0) {
      ESP_LOGE(TAG, "No data read from I2S");
      continue;
    } else if (bytes_read < i2s_bytes_to_read) {
      ESP_LOGW(TAG, "Partial I2S read: %d bytes (expected %d)", bytes_read, i2s_bytes_to_read);
    }

    /* write bytes read by i2s into ring buffer */
    int bytes_written = rb_write(g_audio_capture_buffer,
                                 (uint8_t*)g_i2s_read_buffer, bytes_read, pdMS_TO_TICKS(100));
    if (bytes_written != bytes_read) {
      ESP_LOGI(TAG, "Could only write %d bytes out of %d", bytes_written, bytes_read);
    }
    
    /* update the timestamp (in ms) to let the model know that new data has arrived */
    g_latest_audio_timestamp = g_latest_audio_timestamp +
        ((1000 * (bytes_written / 2)) / kAudioSampleFrequency);
    
    if (bytes_written <= 0) {
      ESP_LOGE(TAG, "Could Not Write in Ring Buffer: %d", bytes_written);
    } else if (bytes_written < bytes_read) {
      ESP_LOGW(TAG, "Partial Write");
    }
  }
#endif
  vTaskDelete(NULL);
}

TfLiteStatus InitAudioRecording() {
  g_audio_capture_buffer = rb_init("tf_ringbuffer", kAudioCaptureBufferSize);
  if (!g_audio_capture_buffer) {
    ESP_LOGE(TAG, "Error creating ring buffer");
    return kTfLiteError;
  }
  /* create CaptureSamples Task which will get the i2s_data from mic and fill it
   * in the ring buffer */
  xTaskCreate(CaptureSamples, "CaptureSamples", 1024 * 4, NULL, 10, NULL);
  while (!g_latest_audio_timestamp) {
    vTaskDelay(1); // one tick delay to avoid watchdog
  }
  ESP_LOGI(TAG, "Audio Recording started");
  return kTfLiteOk;
}

TfLiteStatus GetAudioSamples1(int* audio_samples_size, int16_t** audio_samples)
{
  if (!g_is_audio_initialized) {
    TfLiteStatus init_status = InitAudioRecording();
    if (init_status != kTfLiteOk) {
      return init_status;
    }
    g_is_audio_initialized = true;
  }
  int bytes_read =
    rb_read(g_audio_capture_buffer, (uint8_t*)(g_audio_output_buffer), 16000, 1000);
  if (bytes_read < 0) {
    ESP_LOGI(TAG, "Couldn't read data in time");
    bytes_read = 0;
  }
  *audio_samples_size = bytes_read;
  *audio_samples = g_audio_output_buffer;
  return kTfLiteOk;
}

TfLiteStatus GetAudioSamples(int start_ms, int duration_ms,
                             int* audio_samples_size, int16_t** audio_samples) {
  if (!g_is_audio_initialized) {
    TfLiteStatus init_status = InitAudioRecording();
    if (init_status != kTfLiteOk) {
      return init_status;
    }
    g_is_audio_initialized = true;
  }
  /* copy 160 samples (320 bytes) into output_buff from history */
  memcpy((void*)(g_audio_output_buffer), (void*)(g_history_buffer),
         history_samples_to_keep * sizeof(int16_t));

  /* copy 320 samples (640 bytes) from rb at ( int16_t*(g_audio_output_buffer) +
   * 160 ), first 160 samples (320 bytes) will be from history */
  int bytes_read =
      rb_read(g_audio_capture_buffer,
              ((uint8_t*)(g_audio_output_buffer + history_samples_to_keep)),
              new_samples_to_get * sizeof(int16_t), pdMS_TO_TICKS(200));
  if (bytes_read < 0) {
    ESP_LOGE(TAG, " Model Could not read data from Ring Buffer");
  } else if (bytes_read < new_samples_to_get * sizeof(int16_t)) {
    ESP_LOGD(TAG, "RB FILLED RIGHT NOW IS %d",
             rb_filled(g_audio_capture_buffer));
    ESP_LOGD(TAG, " Partial Read of Data by Model ");
    ESP_LOGV(TAG, " Could only read %d bytes when required %d bytes ",
             bytes_read, (int) (new_samples_to_get * sizeof(int16_t)));
  }

  /* copy 320 bytes from output_buff into history */
  memcpy((void*)(g_history_buffer),
         (void*)(g_audio_output_buffer + new_samples_to_get),
         history_samples_to_keep * sizeof(int16_t));

  *audio_samples_size = kMaxAudioSampleSize;
  *audio_samples = g_audio_output_buffer;
  return kTfLiteOk;
}

int32_t LatestAudioTimestamp() { return g_latest_audio_timestamp; }

TfLiteStatus GetAudioTestData(int* audio_samples_size, int16_t** audio_samples) {
  *audio_samples_size = 0;
  *audio_samples = nullptr;
  return kTfLiteOk;
}

bool load_wav_pcm16_simple(const char* path, std::vector<int16_t>& out_samples) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long file_size = ftell(f);
  if (file_size <= 44) { fclose(f); return false; }
  long data_bytes = file_size - 44;
  long sample_count = data_bytes / sizeof(int16_t);
  out_samples.resize(sample_count);
  fseek(f, 44, SEEK_SET); 
  size_t r = fread(out_samples.data(), sizeof(int16_t), sample_count, f);
  fclose(f);
  return r == (size_t)sample_count;
}

//-----------------------------------------------------------------------------
// A simple runner used by unit tests or host tools.  It mirrors the logic in
// `main_functions.cpp` but accepts an arbitrary buffer of PCM samples so that
// callers can feed in data from WAV files (or generated data) instead of
// from the microphone.

void running_inference_on_audio_samples(int audio_samples_size, int16_t* audio_samples) {
  static bool initialized = false;
  static tflite::MicroInterpreter* interpreter = nullptr;
  static TfLiteTensor* input_tensor = nullptr;
  constexpr int kTestArenaSize = 30 * 1024;
  static uint8_t arena[kTestArenaSize];
  static int8_t input_buffer[kFeatureElementCount];

  if (!initialized) {
    const tflite::Model* model = tflite::GetModel(g_model);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
      MicroPrintf("Model schema version %d not supported.", model->version());
      return;
    }

    static tflite::MicroMutableOpResolver<4> resolver;
    resolver.AddDepthwiseConv2D();
    resolver.AddFullyConnected();
    resolver.AddSoftmax();
    resolver.AddReshape();

    static tflite::MicroInterpreter static_interpreter(
        model, resolver, arena, kTestArenaSize);
    interpreter = &static_interpreter;

    if (interpreter->AllocateTensors() != kTfLiteOk) {
      MicroPrintf("AllocateTensors() failed");
      return;
    }

    input_tensor = interpreter->input(0);
    if ((input_tensor->dims->size != 2) ||
        (input_tensor->dims->data[0] != 1) ||
        (input_tensor->dims->data[1] != kFeatureElementCount) ||
        (input_tensor->type != kTfLiteInt8)) {
      MicroPrintf("Bad input tensor parameters");
      return;
    }

    initialized = true;
  }

  if (audio_samples_size <= 0 || audio_samples == nullptr) {
    MicroPrintf("No audio samples provided");
    return;
  }

  Features features;
  if (GenerateFeatures(audio_samples, (size_t)audio_samples_size, &features) != kTfLiteOk) {
    MicroPrintf("Feature generation failed");
    return;
  }

  memcpy(input_buffer, features, kFeatureElementCount);
  memcpy(tflite::GetTensorData<int8_t>(input_tensor), input_buffer,
         kFeatureElementCount);

  if (interpreter->Invoke() != kTfLiteOk) {
    MicroPrintf("Interpreter Invoke() failed");
    return;
  }

  TfLiteTensor* output = interpreter->output(0);
  float output_scale = output->params.scale;
  int output_zero_point = output->params.zero_point;
  const int8_t* result_data = tflite::GetTensorData<int8_t>(output);

  int best_index = 0;
  float best_score = -1e9f;
  for (int i = 0; i < kCategoryCount; ++i) {
    float score = (result_data[i] - output_zero_point) * output_scale;
    if (score > best_score) {
      best_score = score;
      best_index = i;
    }
  }

  MicroPrintf("Inference result: %s (score=%.3f)",
             kCategoryLabels[best_index], static_cast<double>(best_score));
}

void test_from_wav_and_run(const char* wav_path) {
  std::vector<int16_t> samples;
  if (!load_wav_pcm16_simple(wav_path, samples)) {
    return;
  }
  running_inference_on_audio_samples((int)samples.size(), samples.data());
}