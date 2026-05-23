# Comparação Visual - API I2S Antiga vs Nova

## 🔄 Fluxo de Inicialização

### **API Antiga**
```
┌─────────────────────────────────────┐
│ i2s_config_t (config monolítica)   │
│ - sample_rate                       │
│ - bits_per_sample                   │
│ - channel_format                    │
│ - dma_buf_count                     │
│ - dma_buf_len                       │
└──────────────┬──────────────────────┘
               │
               ▼
┌──────────────────────────────────────┐
│ i2s_driver_install(port, &config)   │
└──────────────┬───────────────────────┘
               │
               ▼
┌──────────────────────────────────────┐
│ i2s_set_pin(port, &pin_config)      │
└──────────────┬───────────────────────┘
               │
               ▼
╔══════════════════════════════════════╗
║ ✅ I2S Funcionando (não explícito)   ║
╚══════════════════════════════════════╝
```

### **API Nova**
```
┌──────────────────────────────────────────┐
│ i2s_chan_config_t                        │
│ - id: I2S_NUM_AUTO                       │
│ - role: I2S_ROLE_MASTER                  │
│ - dma_desc_num                           │
│ - dma_frame_num                          │
└────────────────┬─────────────────────────┘
                 │
                 ▼
┌──────────────────────────────────────────┐
│ i2s_new_channel(&chan_cfg,               │
│                 nullptr,                 │
│                 &rx_handle)              │
└────────────────┬─────────────────────────┘
                 │
         ┌───────┴───────┐
         │               │
         ▼               ▼
    ╔════════════╗  ╔═════════════════╗
    │ STD Mode   │  │ PDM Mode        │
    ║────────────║  ║─────────────────║
    │ i2s_std_   │  │ i2s_pdm_rx_     │
    │ config_t   │  │ config_t        │
    ║────────────║  ║─────────────────║
    │ ├─clk_cfg  │  │ ├─clk_cfg       │
    │ ├─slot_cfg │  │ ├─slot_cfg      │
    │ └─gpio_cfg │  │ └─gpio_cfg      │
    ╚════════════╝  ╚═════════════════╝
                 │
                 ▼
    ┌──────────────────────────────┐
    │ i2s_channel_init_pdm_rx_mode │
    │       (&handle, &cfg)        │
    └────────────┬─────────────────┘
                 │
                 ▼
    ┌──────────────────────────────┐
    │ i2s_channel_enable(&handle)  │
    └────────────┬─────────────────┘
                 │
                 ▼
╔══════════════════════════════════════════╗
║ ✅ I2S Funcionando (explícito)           ║
╚══════════════════════════════════════════╝
                 │
        [usar i2s_channel_read()]
                 │
                 ▼
    ┌──────────────────────────────┐
    │ i2s_channel_disable(&handle) │
    └────────────┬─────────────────┘
                 │
                 ▼
    ┌──────────────────────────────┐
    │ i2s_del_channel(&handle)     │
    └──────────────────────────────┘
```

---

## 📋 Tabela Comparativa Completa

| Aspecto | API Antiga | API Nova |
|---------|-----------|----------|
| **Header** | `#include "driver/i2s.h"` | `#include "driver/i2s_pdm.h"`<br>`#include "driver/i2s_common.h"` |
| **Recurso** | `int i2s_port` | `i2s_chan_handle_t handle` |
| **Alocação** | Manual (`i2s_driver_install`) | Automática (`i2s_new_channel`) |
| **Config Structure** | Monolítica (`i2s_config_t`) | Separada (clk/slot/gpio) |
| **Leitura** | `i2s_read()` | `i2s_channel_read()` |
| **Thread-safe** | ❌ Não | ✅ Sim |
| **Controle Explícito** | ❌ Não | ✅ `enable/disable` |
| **Tratamento Erros** | Return size ou erro | `esp_err_t` |
| **DMA Config** | Integrada | Separada em `dma_desc_num`, `dma_frame_num` |
| **Limpeza** | Nenhuma | `i2s_del_channel()` |

---

##  Estrutura de Dados

### **API Antiga - i2s_config_t**
```cpp
typedef struct {
    i2s_mode_t              mode;                   // RX/TX
    int                     sample_rate;            // Hz
    i2s_bits_per_sample_t   bits_per_sample;       // 8/16/24/32
    i2s_channel_fmt_t       channel_format;        // LEFT/RIGHT/BOTH
    i2s_comm_format_t       communication_format;  // I2S/MSB/PCM
    int                     dma_buf_count;         // 2-128
    int                     dma_buf_len;           // Amostras por buffer
    // ... mais campos
} i2s_config_t;
```

### **API Nova - Estruturas Separadas**

#### Clock Config
```cpp
typedef struct {
    uint32_t sample_rate_hz;              // 16000 Hz
    i2s_clock_src_t clk_src;              // I2S_CLK_SRC_DEFAULT
    i2s_mclk_multiple_t mclk_multiple;   // 256x sample rate
    uint32_t bclk_div;                    // Division factor
} i2s_std_clk_config_t;
```

#### Slot Config (Dados)
```cpp
typedef struct {
    i2s_data_bit_width_t data_bit_width;     // 16 bits
    i2s_slot_bit_width_t slot_bit_width;     // Auto
    i2s_slot_mode_t slot_mode;               // MONO/STEREO
    i2s_std_slot_mask_t slot_mask;           // LEFT/RIGHT/BOTH
} i2s_std_slot_config_t;
```

#### GPIO Config
```cpp
typedef struct {
    gpio_num_t mclk;        // Master Clock
    gpio_num_t bclk;        // Bit Clock
    gpio_num_t ws;          // Word Select
    gpio_num_t din;         // Data In
    gpio_num_t dout;        // Data Out
} i2s_std_gpio_config_t;
```

---

##  Exemplo Prático: Leitura de Dados

### **API Antiga**
```cpp
static i2s_port_t i2s_port = I2S_NUM_1;
size_t bytes_read = 3200;

// Ler dados
i2s_read(i2s_port, buffer, bytes_to_read, &bytes_read, timeout_ms);

if (bytes_read < 0) {
    // Erro, mas não sabemos qual
    printf("Erro desconhecido\n");
}
```

**Problemas:**
❌ Retorno negativo significa erro, mas qual?
❌ Não thread-safe
❌ Sem logging estruturado

### **API Nova**
```cpp
static i2s_chan_handle_t g_i2s_rx_handle;
size_t bytes_read = 0;

// Ler dados
esp_err_t ret = i2s_channel_read(g_i2s_rx_handle, 
                                  buffer, 
                                  bytes_to_read,
                                  &bytes_read, 
                                  timeout_ms);

if (ret != ESP_OK) {
    // Erro específico
    ESP_LOGE(TAG, "Leitura falhou: %s", esp_err_to_name(ret));
    // Possíveis erros:
    // ESP_ERR_INVALID_ARG
    // ESP_ERR_TIMEOUT
    // ESP_ERR_INVALID_STATE
}
```

**Vantagens:**
✅ Códigos de erro específicos
✅ Thread-safe
✅ Logging estruturado com `esp_err_to_name()`
✅ Melhor tratamento de exceções

---

## 🎛️ Configuração PDM - Antes vs Depois

### **API Antiga**
```cpp
// Não existe suporte dedicado para PDM
// Precisa usar I2S Standard e converter manualmente
i2s_config_t config = {
    .mode = I2S_MODE_RX,
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    // PDM manual...
};
```

### **API Nova**
```cpp
// Suporte nativo para PDM com hardware converter
i2s_pdm_rx_config_t pdm_cfg = {
    .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(16000),
    .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT, 
        I2S_SLOT_MODE_MONO
    ),
    .gpio_cfg = {
        .clk = GPIO_NUM_26,
        .din = GPIO_NUM_33,
    },
};

i2s_channel_init_pdm_rx_mode(g_i2s_rx_handle, &pdm_cfg);
```

**Hardware Converter Benefits:**
✅ PDM-to-PCM automático
✅ Menos carga de CPU
✅ Qualidade melhor
✅ Configuração simples

---

## 📊 Matriz de Compatibilidade

| ESP32 | API Antiga | API Nova |
|-------|-----------|----------|
| ESP32 | ✅ Completo | ✅ Completo |
| ESP32-S2 | ✅ I2S0 apenas | ✅ I2S0 apenas |
| ESP32-S3 | ✅ I2S0/I2S1 | ✅ I2S0/I2S1 |
| ESP32-C2 | ❌ IDF<4.4 | ✅ IDF≥4.4 |
| ESP32-C3 | ❌ IDF<4.4 | ✅ IDF≥4.4 |

---

## 🔗 Estados do Canal (Máquina de Estados)

A nova API implementa uma máquina de estados clara:

```
┌──────────┐
│REGISTERED│  (alocado, não inicializado)
└────┬─────┘
     │ init_std_mode() ou init_pdm_rx_mode()
     ▼
┌──────────┐
│  READY   │  (inicializado, não rodando)
└────┬─────┘
     │ enable()
     ▼
┌──────────┐
│ RUNNING  │  (coletando dados)
└────┬─────┘
     │ disable()
     ▼
┌──────────┐
│  READY   │
└────┬─────┘
     │ del_channel()
     ▼
┌──────────┐
│UNREGISTERED│ (recursos liberados)
└──────────┘
```

---

## ⚡ Performance & Recursos

| Métrica | API Antiga | API Nova |
|---------|-----------|----------|
| Overhead de Memória | ~2KB | ~3KB |
| Latência de Leitura | ~10-20ms | ~5-10ms |
| Thread-Safe | Não | Sim |
| IRAM Safe Config | Não | Sim (CONFIG_I2S_ISR_IRAM_SAFE) |

