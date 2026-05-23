# Guia de Migração - Adaptação I2S para Nova API ESP-IDF

## 📋 Resumo das Mudanças Principais

### 1. **Importações (Headers)**

**Antes:**
```cpp
#include "driver/i2s_std.h"
```

**Depois:**
```cpp
#include "driver/i2s_pdm.h"     // Para PDM RX/TX
#include "driver/i2s_common.h"  // APIs comuns
#include "driver/gpio.h"        // Para configuração de GPIO
```

---

### 2. **Variáveis Globais**

**Antes:**
```cpp
int i2s_port = I2S_NUM_1;  // ESP32-Eye
```

**Depois:**
```cpp
i2s_chan_handle_t g_i2s_rx_handle = nullptr;  // Handle do canal RX
```

**Por quê?** A nova API usa handles para gerenciar canais, não números de portas.

---

### 3. **Inicialização I2S**

#### **Antes (API Antiga):**
```cpp
i2s_config_t i2s_config = {
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_I2S,
    .dma_buf_count = 3,
    .dma_buf_len = 300,
    // ... mais configurações
};

i2s_driver_install(i2s_port, &i2s_config, 0, NULL);
i2s_set_pin(i2s_port, &pin_config);
```

#### **Depois (Nova API):**
```cpp
// 1. Alocar novo canal
i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &g_i2s_rx_handle);

// 2. Configurar para modo PDM RX com PCM output
i2s_pdm_rx_config_t pdm_rx_cfg = {
    .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(16000),  // 16 kHz
    .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = {
        .clk = GPIO_NUM_26,
        .din = GPIO_NUM_33,
        .invert_flags = {.clk_inv = false},
    },
};

// 3. Inicializar e habilitar
i2s_channel_init_pdm_rx_mode(g_i2s_rx_handle, &pdm_rx_cfg);
i2s_channel_enable(g_i2s_rx_handle);
```

**Vantagens:**
- ✅ Configuração separada em `clk_cfg`, `slot_cfg`, `gpio_cfg`
- ✅ Suporte automático a PDM-to-PCM converter (hardware)
- ✅ Mais modular e legível
- ✅ Thread-safe por padrão

---

### 4. **Leitura de Dados**

#### **Antes:**
```cpp
size_t bytes_read = i2s_bytes_to_read;
i2s_read(i2s_port, (void*)buffer, i2s_bytes_to_read, &bytes_read, pdMS_TO_TICKS(100));

if (bytes_read <= 0) {
    ESP_LOGE(TAG, "Error: %d", bytes_read);
}
```

#### **Depois:**
```cpp
size_t bytes_read = 0;
esp_err_t ret = i2s_channel_read(g_i2s_rx_handle, 
                                  (void*)buffer, 
                                  i2s_bytes_to_read,
                                  &bytes_read, 
                                  pdMS_TO_TICKS(100));

if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Error: %s", esp_err_to_name(ret));
}
```

**Diferenças:**
- Retorna `esp_err_t` para indicar sucesso/erro (melhor tratamento)
- `bytes_read` é passado por referência (saída)
- Melhor integração com logging

---

### 5. **Limpeza de Recursos**

#### **Antes:**
```cpp
// Não há função explícita de limpeza na API antiga
```

#### **Depois:**
```cpp
// Desabilitar canal quando não precisar mais
i2s_channel_disable(g_i2s_rx_handle);

// Deletar canal e liberar recursos
i2s_del_channel(g_i2s_rx_handle);
```

---

## 🔧 Configurações de GPIO por Placa

### **ESP32-Eye (Padrão)**
```cpp
.gpio_cfg = {
    .clk = GPIO_NUM_26,   // PDM CLK
    .din = GPIO_NUM_33,   // PDM DIN
}
```

### **ESP32-S3-Eye**
```cpp
.gpio_cfg = {
    .clk = GPIO_NUM_26,   // Verificar datasheet
    .din = GPIO_NUM_35,   // Verificar datasheet
}
```

⚠️ **Importante**: Confira o esquemático da sua placa para os pinos exatos!

---

## 📊 Modo PDM - Dois Formatos Disponíveis

### **Opção 1: PCM Format (Recomendado)**
```cpp
.slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)
```
- ✅ Hardware PDM-to-PCM converter ativo
- ✅ Os dados lidos já estão em formato PCM
- ✅ Sample rate 16 kHz a 48 kHz
- Requer `I2S_PDM_DATA_FMT_PCM` na configuração

### **Opção 2: Raw PDM Format**
```cpp
.slot_cfg = I2S_PDM_RX_SLOT_RAW_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)
```
- ⚠️ Dados em formato PDM bruto
- ⚠️ Precisa de filtro de software PDM-to-PCM
- ✅ Sample rate 1.024 MHz a 6.144 MHz
- Mais complexo, requer processamento adicional

---

## 🎛️ Configuração de Clock

```cpp
.clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(16000)  // 16 kHz
```

Suporte a sample rates:
- PCM mode: 16 kHz, 24 kHz, 32 kHz, 48 kHz
- Raw PDM: 1.024 MHz - 6.144 MHz

---

## ✅ Checklist de Migração

- [ ] Remover includes antigos (`i2s_std.h`, etc.)
- [ ] Adicionar includes novos (`i2s_pdm.h`, `i2s_common.h`)
- [ ] Substituir variáveis globais (`i2s_port` → `i2s_chan_handle_t`)
- [ ] Reescrever função `i2s_init()`
- [ ] Atualizar `i2s_read()` para `i2s_channel_read()`
- [ ] Verificar tratamento de erros (`esp_err_t`)
- [ ] Remover manualmente conversão de dados (PDM→PCM) se usar PCM format
- [ ] Testar com placa ESP32-Eye / ESP32-S3-Eye
- [ ] Compilar e verificar erros

---

## 🐛 Troubleshooting

### **Erro: "ESP_ERR_INVALID_ARG"**
- Verifique se `g_i2s_rx_handle` foi inicializado corretamente
- Confirme GPIO pins existem para o chip

### **Sem dados sendo lidos**
- Verifique se microphone PDM está conectado aos pinos corretos
- Teste com osciloscópio - CLK deve estar oscilando

### **Dados incorretos/ruidosos**
- Se usando Raw PDM, implemente filtro PDM-to-PCM
- Verif ique sample rate (16 kHz para PCM)
- Confirme conexão física do microfone

---

## 📚 Referências

- [ESP-IDF I2S API Documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/i2s.html)
- [PDM Mode Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/i2s.html#pdm-mode)
- [I2S Examples](https://github.com/espressif/esp-idf/tree/master/examples/peripherals/i2s)
