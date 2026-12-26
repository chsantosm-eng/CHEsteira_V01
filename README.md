```python
import zipfile, os

print("Files:", sorted(os.listdir(".")))
with zipfile.ZipFile("CHEsteira_ESP32_Desktop_v23_v12_final.zip", "r") as zf:
    ino = zf.read(zf.namelist()[0]).decode("utf-8")

lines = ino.splitlines()
print(f"Total lines: {len(lines)}")

# Print header, pin defines, network/MQTT defines, enums, and state machine overview
for i in range(0, 100):
    print(f"{i+1:4d}: {lines[i]}")


```

```text
Files: ['CHEsteira_Desktop-v23_v11.zip', 'CHEsteira_Desktop-v23_v11_final.zip', 'CHEsteira_ESP32_Desktop_v23_v12.zip', 'CHEsteira_ESP32_Desktop_v23_v12_final.zip', 'CHEsteira_Mobile_Paisagem_v23_v11.zip', 'CHEsteira_Mobile_Paisagem_v23_v12.zip', 'CHEsteira_Mobile_Paisagem_v23_v13.zip', 'input_file_0.png']
Total lines: 1702
   1: #include <WiFi.h>                                                               // Biblioteca de conexão Wi-Fi do ESP32
   2: #include <PubSubClient.h>                                                       // Biblioteca cliente MQTT
   3: #include <SPI.h>                                                                // Biblioteca de comunicação SPI
   4: #include <Adafruit_GFX.h>                                                       // Biblioteca gráfica base Adafruit
   5: #include <Adafruit_ST7789.h>                                                    // Driver do display TFT ST7789
   6: #include <time.h>                                                               // Biblioteca de data/hora NTP
   7: 
   8: // --- DEFINIÇÕES DE HARDWARE (DISPLAY TFT 2.8" V1.1) ---                       // Bloco de pinagem do display
   9: #define TFT_CS        10                                                        // Pino Chip Select do TFT
  10: #define TFT_DC        9                                                         // Pino Data/Command do TFT
  11: #define TFT_RST       14                                                        // Pino Reset do TFT
  12: #define TFT_MOSI      11                                                        // Pino MOSI (dados SPI)
  13: #define TFT_SCLK      12                                                        // Pino SCLK (clock SPI)
  14: #define TFT_MISO      -1                                                        // MISO não utilizado no display
  15: 
  16: // --- DEFINIÇÕES DE BOTÕES FÍSICOS (INPUT_PULLUP -> GND) ---                   // Bloco de pinagem das botoeiras
  17: #define BTN_DESLIGA   38                                                        // Desliga / Próximo item na config
  18: #define BTN_HORARIO   39                                                        // Ligar Horário / Aumentar (+)
  19: #define BTN_ANTIHOR   40                                                        // Anti-horário / Diminuir (-)
  20: #define BTN_RESET     1                                                         // Reset de lote / alerta (INPUT_PULLUP)
  21: 
  22: // --- DEFINIÇÕES DE SAÍDAS: INVERSOR WEG CFW100 ---                            // Bloco de controle do inversor
  23: #define INV_HORARIO   4                                                         // Comando de giro horário
  24: #define INV_ANTIHOR   5                                                         // Comando de giro anti-horário
  25: #define INV_VEL_PWM   6                                                         // Saída PWM para referência de velocidade
  26: 
  27: // --- DEFINIÇÕES DE SAÍDAS: ATUADORES ELETROPNEUMÁTICOS ---                    // Bloco de pinagem das válvulas
  28: #define ATUADOR_Y1    7                                                         // Y1: Cilindro municiador
  29: #define ATUADOR_Y2    15                                                        // Y2: Fixação dupla horizontal
  30: #define ATUADOR_Y3    16                                                        // Y3: Ferramenta 01 (Ponteira)
  31: 
  32: // --- SAÍDAS: LED, BUZZER E IMPRESSORA DE CÓDIGO DE BARRAS ---                 // Bloco de sinalização e periféricos
  33: #define LED_FIM_CONT  17                                                        // LED vermelho físico externo
  34: #define BUZZER_PIN    18                                                        // Buzzer de aviso sonoro
  35: #define IMPRESSORA_BC 21                                                        // NOVA saída: aciona impressora de barras
  36: 
  37: // --- DEFINIÇÕES DE ENTRADAS: SENSORES INDUSTRIAIS ---                         // Bloco de pinagem dos sensores
  38: #define SENSOR_SS1    41                                                        // SS1: Sensor óptico antes de Y2/Y3
  39: #define SENSOR_SS2    2                                                         // NOVO SS2: Sensor da impressora de barras
  40: #define SENSOR_SS3    42                                                        // SS3: Sensor fim da esteira (antigo SS2)
  41: 
  42: // --- CONFIGURAÇÕES DE REDE, MQTT E NTP ---                                    // Parâmetros de comunicação
  43: const char* WIFI_SSID     = "Sueli";                                            // Nome da rede Wi-Fi
  44: const char* WIFI_PASS     = "Su260269";                                         // Senha da rede Wi-Fi
  45: const char* MQTT_BROKER   = "broker.hivemq.com";                                // Endereço do broker MQTT público
  46: const int   MQTT_PORT     = 1883;                                               // Porta TCP padrão do MQTT
  47: const char* TOPIC_CMD     = "esteira/weg/comando";                              // Tópico de recebimento de comandos
  48: const char* TOPIC_STATUS  = "esteira/weg/status";                               // Tópico de publicação de status
  49: 
  50: const char* NTP_SERVER    = "pool.ntp.org";                                     // Servidor NTP para relógio
  51: const long  GMT_OFFSET    = -3 * 3600;                                          // Fuso horário UTC-3 (Brasília)
  52: const int   DAYLIGHT_OFF  = 0;                                                  // Sem horário de verão
  53: 
  54: // --- OBJETOS GLOBAIS ---                                                      // Instâncias de periféricos
  55: SPIClass spiDisplay(FSPI);                                                      // Barramento FSPI para o display
  56: Adafruit_ST7789 tft = Adafruit_ST7789(&spiDisplay, TFT_CS, TFT_DC, TFT_RST);    // Objeto de desenho do TFT
  57: WiFiClient espClient;                                                           // Cliente TCP sobre Wi-Fi
  58: PubSubClient mqtt(espClient);                                                   // Cliente MQTT sobre TCP
  59: 
  60: // --- ESTADOS DA MÁQUINA DE ESTADOS (COMPATÍVEL DESKTOP-v23) ---               // Enumeração das etapas do ciclo
  61: enum EstadoEsteira {                                                            // Início do enum de estados
  62:   PARADA,                                                                       // Máquina parada aguardando comando
  63:   MUNICIANDO,                                                                   // Y1 avançado empurrando peça
  64:   TRANSPORTANDO_ATE_SS1,                                                        // Deslocamento até SS1 (Ferramenta 01)
  65:   DELAY_POS_SS1,                                                                // Atraso após detectar SS1
  66:   FIXANDO_PECA,                                                                 // Y2 trava a peça lateralmente
  67:   MARCANDO_PECA,                                                                // Y3 atua sobre a peça (Ferramenta 01)
  68:   RECUANDO_MARCADOR,                                                            // Y3 recua antes de soltar Y2
  69:   TRANSPORTANDO_ATE_SS2,                                                        // Deslocamento até SS2 (Impressora BC)
  70:   IMPRIMINDO_BARRAS,                                                            // Aciona impressora de código de barras
  71:   TRANSPORTANDO_ATE_SS3,                                                        // Deslocamento até SS3 (Saída/Palete)
  72:   CAINDO_PALETE,                                                                // Animação da peça caindo no palete
  73:   MANUAL_ANTIHORARIO,                                                           // Modo manual reverso (anti-horário)
  74:   META_ATINGIDA                                                                 // Fim de lote com alerta ativo
  75: };                                                                              // Fim do enum de estados
  76: 
  77: // --- FERRAMENTAS SELECIONÁVEIS PARA A ESTAÇÃO Y3 ---                          // Substitui a resistência de marcação
  78: enum FerramentaY3 {                                                             // Enumeração das 3 ferramentas
  79:   FERR_FURADEIRA = 0,                                                           // Furadeira (gira)
  80:   FERR_LIXADEIRA = 1,                                                           // Lixadeira (gira)
  81:   FERR_PULSADOR  = 2                                                            // Pulsador (avança e recua)
  82: };                                                                              // Fim do enum de ferramentas
  83: 
  84: // --- VARIÁVEIS DE CONTROLE E PROCESSO ---                                     // Variáveis dinâmicas do sistema
  85: EstadoEsteira estadoAtual   = PARADA;                                           // Estado inicial da máquina
  86: bool sistemaAtivo           = false;                                            // Indica ciclo automático ligado
  87: bool sentidoHorario         = true;                                             // Sentido atual (true = horário)
  88: bool esteiraGirando         = false;                                            // Indica motor da esteira acionado
  89: bool ledFimContagem         = false;                                            // Estado lógico do LED FIM no topo
  90: bool piscaAlerta            = false;                                            // Alterna LED vermelho + buzzer
  91: bool impressoraAtiva        = false;                                            // Estado da saída IMPRESSORA_BC
  92: bool pecaTemBarcode         = false;                                            // Indica se a peça atual recebeu etiqueta
  93: bool simSS1                 = false;                                            // Flag de pulso remoto em SS1
  94: bool simSS2                 = false;                                            // Flag de pulso remoto em SS2 (impressora)
  95: bool simSS3                 = false;                                            // Flag de pulso remoto em SS3 (saída)
  96: unsigned long tPulsoSS1     = 0;                                                // Tempo de retenção visual de SS1
  97: unsigned long tPulsoSS2     = 0;                                                // Tempo de retenção visual de SS2
  98: unsigned long tPulsoSS3     = 0;                                                // Tempo de retenção visual de SS3
  99: int  velocidadeMin          = 20;                                               // Velocidade mínima permitida (%)
 100: int  velocidadeMax          = 90;                                               // Velocidade máxima permitida (%)


```

### Enunciado do Projeto — Célula de Manufatura e Paletização (`CHEsteira V01`)

#### 1. Objetivo e Funcionamento

A **Célula de Manufatura e Paletização** é um sistema didático/industrial automatizado, controlado por um microcontrolador **ESP32-S3**, que simula e comanda uma linha de esteira transportadora com acionamento por **inversor de frequência WEG CFW100**, três atuadores eletropneumáticos (**Y1, Y2 e Y3**), uma **impressora de código de barras**, três sensores ópticos (**SS1, SS2 e SS3**), sinalização audiovisual de fim de lote e interface IHM local (**display TFT ST7789 2.8"**) integrada a um **aplicativo supervisório remoto (PWA mobile em modo paisagem)** via MQTT.

O ciclo automático de operação segue uma máquina de estados sequencial:

1. **Parada (`PARADA`):** aguarda comando local (botoeiras físicas) ou remoto (aplicativo MQTT).
2. **Municiamento (`MUNICIANDO`):** o atuador **Y1** avança para empurrar uma peça do magazine para a esteira.
3. **Transporte até SS1 (`TRANSPORTANDO_ATE_SS1`):** a esteira gira no sentido horário até a peça ser detectada pelo sensor **SS1**.
4. **Atraso pós-SS1 (`DELAY_POS_SS1`):** aguarda o tempo de estabilização configurado (`tempoDelaySS1`).
5. **Fixação (`FIXANDO_PECA`):** o atuador duplo **Y2** avança para travar a peça na estação da ferramenta 01.
6. **Atuação da Ferramenta 01 (`MARCANDO_PECA`):** o atuador **Y3** atua pelo tempo programado (`tempoY3`), utilizando a ferramenta selecionada (**0 = Furadeira**, **1 = Lixadeira** ou **2 = Pulsador**).
7. **Recuo (`RECUANDO_MARCADOR`):** **Y3** recua antes da liberação de **Y2**.
8. **Transporte até SS2 e Etiquetagem (`TRANSPORTANDO_ATE_SS2` / `IMPRIMINDO_BARRAS`):** a peça segue até o sensor **SS2**, que dispara o pulso não bloqueante da **impressora de código de barras** (`IMPRESSORA_BC`) pelo tempo `tempoBarcode`.
9. **Transporte até SS3 e Paletização (`TRANSPORTANDO_ATE_SS3` / `CAINDO_PALETE`):** ao atingir **SS3**, a peça é encaminhada ao palete e os contadores do lote (`contadorPecas`) e totalizador geral (`totalPecas`) são incrementados.
10. **Fim de Lote (`META_ATINGIDA`):** ao atingir `metaPecas`, a esteira para e o **LED vermelho** + **buzzer** piscam/soam em intervalos de 450 ms até o acionamento do botão **RESET** (ou aumento da meta).
11. **Modo Manual Reverso (`MANUAL_ANTIHORARIO`):** permite acionar a esteira em sentido anti-horário, com intertravamento impedindo comando simultâneo com o sentido horário.

---

#### 2. Implementação

* **Controlador e IHM Local:** o firmware (`CHEsteira_ESP32_Desktop_v23.ino`) roda no **ESP32-S3** e atualiza um display **TFT ST7789 2.8"** (320×240, paleta **BGR565**) via barramento **FSPI**, com cache anti-flicker para redesenhar apenas regiões alteradas. Os parâmetros (tempos, faixa de velocidade, ferramenta e meta) podem ser ajustados diretamente no menu local acessado pelo combo de teclas físicas **GPIO 39 + GPIO 40** pressionadas por 3 segundos.


* **Comunicação em Tempo Real:** o ESP32 conecta-se ao Wi-Fi configurado no código, sincroniza o relógio via **NTP** (`pool.ntp.org`, UTC-3) e troca mensagens JSON/texto com o broker público **`broker.hivemq.com`** usando os tópicos:
* **`esteira/weg/comando`** (recebe comandos como `STOP`, `DIR_HOR`, `DIR_ANTI`, `VEL:<x>`, `VELFERR:<10..100>`, `FERR:<0|1|2>`, `TBC:<ms>`, `SIM_SS1`, `SIM_SS2_BC`, `SIM_SS3`).
* **`esteira/weg/status`** (publica periodicamente o estado completo da célula, I/Os, contadores e parâmetros).


* **Aplicativo Mobile (PWA):** desenvolvido em HTML5/CSS3/JS (`index.html`, `manifest.json`, `sw.js`, `icon.svg`) com conexão **MQTT over WebSockets** (`wss://[broker.hivemq.com:8884/mqtt](https://broker.hivemq.com:8884/mqtt)`), layout otimizado para celular em **modo paisagem** sem rolagem na aba de operação, botão **`FULL`** para tela cheia e publicação via **GitHub Pages** (`[https://chsantosm-eng.github.io/chesteira-app/](https://chsantosm-eng.github.io/chesteira-app/)`), permitindo instalação direta na tela inicial do Android ou iOS.



---

#### 3. Lista de Ligação Completa (ESP32-S3)

##### Display TFT ST7789 2.8" V1.1 (Barramento FSPI)

| Sinal do Display | GPIO ESP32-S3 | Função |
| --- | --- | --- |
| **CS** | `GPIO 10` | Chip Select (`TFT_CS`) |
| **DC** | `GPIO 9` | Data / Command (`TFT_DC`) |
| **RST** | `GPIO 14` | Reset do display (`TFT_RST`) |
| **MOSI (SDA)** | `GPIO 11` | Dados SPI (`TFT_MOSI`) |
| **SCLK (SCK)** | `GPIO 12` | Clock SPI (`TFT_SCLK`) |
| **MISO** | — | Não utilizado (`-1`) |
| **VCC / GND / BL** | `3,3 V / GND / 3,3 V` | Alimentação lógica e backlight (conforme módulo) |

##### Entradas — Botoeiras Físicas (`INPUT_PULLUP` → ligar ao GND ao pressionar)

| Identificação | GPIO ESP32-S3 | Função Normal | Função no Menu Config |
| --- | --- | --- | --- |
| **S0 — DESLIGA** | `GPIO 38` | Desliga a esteira | Próximo item |
| **S1 — HORÁRIO** | `GPIO 39` | Liga sentido horário | Aumenta valor (`+`) |
| **S2 — ANTI-HORÁRIO** | `GPIO 40` | Liga sentido anti-horário | Diminui valor (`-`) |
| **S3 — RESET** | `GPIO 1` | Reseta lote e silencia alerta | Sair / confirmar |

*(Pressionar **GPIO 39 + GPIO 40** juntos por 3 s entra no menu de configuração local.)*

##### Entradas — Sensores Industriais (`INPUT_PULLUP` → nível lógico LOW ao detectar)

| Identificação | GPIO ESP32-S3 | Função |
| --- | --- | --- |
| **SS1** | `GPIO 41` | Sensor óptico antes de Y2/Y3 (Ferramenta 01) |
| **SS2** | `GPIO 2` | Sensor óptico da impressora de código de barras |
| **SS3** | `GPIO 42` | Sensor óptico de fim da esteira / saída para palete |

##### Saídas — Inversor de Frequência WEG CFW100

| Identificação | GPIO ESP32-S3 | Função |
| --- | --- | --- |
| **INV_HORARIO** | `GPIO 4` | Comando de giro no sentido horário |
| **INV_ANTIHOR** | `GPIO 5` | Comando de giro no sentido anti-horário |
| **INV_VEL_PWM** | `GPIO 6` | Saída PWM de referência de velocidade |

##### Saídas — Atuadores Eletropneumáticos (Válvulas Solenoides)

| Identificação | GPIO ESP32-S3 | Função |
| --- | --- | --- |
| **ATUADOR_Y1** | `GPIO 7` | Cilindro municiador de peças |
| **ATUADOR_Y2** | `GPIO 15` | Fixação dupla horizontal da peça |
| **ATUADOR_Y3** | `GPIO 16` | Acionamento da Ferramenta 01 (Furadeira / Lixadeira / Pulsador) |

##### Saídas — Sinalização e Periféricos

| Identificação | GPIO ESP32-S3 | Função |
| --- | --- | --- |
| **LED_FIM_CONT** | `GPIO 17` | LED vermelho externo de fim de lote |
| **BUZZER_PIN** | `GPIO 18` | Buzzer de aviso sonoro (tom de 2 kHz no fim de lote) |
| **IMPRESSORA_BC** | `GPIO 21` | Acionamento da impressora de código de barras |

---

#### 4. Cuidados Recomendados na Montagem

* **Isolação e acionamento de potência:** os GPIOs do ESP32-S3 operam em **3,3 V**. Utilize módulos **relé**, **MOSFETs** ou **optoacopladores** para acionar as válvulas `Y1`, `Y2`, `Y3`, a impressora de barras e as entradas digitais do WEG CFW100.
* **Sensores de 12 V / 24 V:** caso use sensores industriais PNP/NPN alimentados em 12 V ou 24 V, faça a interface com **optoacoplador** ou divisor resistivo adequado para não aplicar tensão acima de 3,3 V nos pinos `GPIO 41`, `GPIO 2` e `GPIO 42`.
* **Referência de velocidade:** para entrada analógica `0–10 V` do inversor, utilize um **filtro RC + estágio amplificador** a partir de `GPIO 6` (`INV_VEL_PWM`).
* **Referência de terra:** mantenha o **GND** comum entre as fontes de baixa tensão (botoeiras, LED e buzzer) e os circuitos de entrada/saída de controle.
