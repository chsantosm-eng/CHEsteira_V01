#include <WiFi.h>                                                               // Biblioteca de conexão Wi-Fi do ESP32
#include <PubSubClient.h>                                                       // Biblioteca cliente MQTT
#include <SPI.h>                                                                // Biblioteca de comunicação SPI
#include <Adafruit_GFX.h>                                                       // Biblioteca gráfica base Adafruit
#include <Adafruit_ST7789.h>                                                    // Driver do display TFT ST7789
#include <time.h>                                                               // Biblioteca de data/hora NTP

// --- DEFINIÇÕES DE HARDWARE (DISPLAY TFT 2.8" V1.1) ---                       // Bloco de pinagem do display
#define TFT_CS        10                                                        // Pino Chip Select do TFT
#define TFT_DC        9                                                         // Pino Data/Command do TFT
#define TFT_RST       14                                                        // Pino Reset do TFT
#define TFT_MOSI      11                                                        // Pino MOSI (dados SPI)
#define TFT_SCLK      12                                                        // Pino SCLK (clock SPI)
#define TFT_MISO      -1                                                        // MISO não utilizado no display

// --- DEFINIÇÕES DE BOTÕES FÍSICOS (INPUT_PULLUP -> GND) ---                   // Bloco de pinagem das botoeiras
#define BTN_DESLIGA   38                                                        // Desliga / Próximo item na config
#define BTN_HORARIO   39                                                        // Ligar Horário / Aumentar (+)
#define BTN_ANTIHOR   40                                                        // Anti-horário / Diminuir (-)
#define BTN_RESET     1                                                         // Reset de lote / alerta (INPUT_PULLUP)

// --- DEFINIÇÕES DE SAÍDAS: INVERSOR WEG CFW100 ---                            // Bloco de controle do inversor
#define INV_HORARIO   4                                                         // Comando de giro horário
#define INV_ANTIHOR   5                                                         // Comando de giro anti-horário
#define INV_VEL_PWM   6                                                         // Saída PWM para referência de velocidade

// --- DEFINIÇÕES DE SAÍDAS: ATUADORES ELETROPNEUMÁTICOS ---                    // Bloco de pinagem das válvulas
#define ATUADOR_Y1    7                                                         // Y1: Cilindro municiador
#define ATUADOR_Y2    15                                                        // Y2: Fixação dupla horizontal
#define ATUADOR_Y3    16                                                        // Y3: Ferramenta 01 (Ponteira)

// --- SAÍDAS: LED, BUZZER E IMPRESSORA DE CÓDIGO DE BARRAS ---                 // Bloco de sinalização e periféricos
#define LED_FIM_CONT  17                                                        // LED vermelho físico externo
#define BUZZER_PIN    18                                                        // Buzzer de aviso sonoro
#define IMPRESSORA_BC 21                                                        // NOVA saída: aciona impressora de barras

// --- DEFINIÇÕES DE ENTRADAS: SENSORES INDUSTRIAIS ---                         // Bloco de pinagem dos sensores
#define SENSOR_SS1    41                                                        // SS1: Sensor óptico antes de Y2/Y3
#define SENSOR_SS2    2                                                         // NOVO SS2: Sensor da impressora de barras
#define SENSOR_SS3    42                                                        // SS3: Sensor fim da esteira (antigo SS2)

// --- CONFIGURAÇÕES DE REDE, MQTT E NTP ---                                    // Parâmetros de comunicação
const char* WIFI_SSID     = "Sueli";                                            // Nome da rede Wi-Fi
const char* WIFI_PASS     = "Su260269";                                         // Senha da rede Wi-Fi
const char* MQTT_BROKER   = "broker.hivemq.com";                                // Endereço do broker MQTT público
const int   MQTT_PORT     = 1883;                                               // Porta TCP padrão do MQTT
const char* TOPIC_CMD     = "esteira/weg/comando";                              // Tópico de recebimento de comandos
const char* TOPIC_STATUS  = "esteira/weg/status";                               // Tópico de publicação de status

const char* NTP_SERVER    = "pool.ntp.org";                                     // Servidor NTP para relógio
const long  GMT_OFFSET    = -3 * 3600;                                          // Fuso horário UTC-3 (Brasília)
const int   DAYLIGHT_OFF  = 0;                                                  // Sem horário de verão

// --- OBJETOS GLOBAIS ---                                                      // Instâncias de periféricos
SPIClass spiDisplay(FSPI);                                                      // Barramento FSPI para o display
Adafruit_ST7789 tft = Adafruit_ST7789(&spiDisplay, TFT_CS, TFT_DC, TFT_RST);    // Objeto de desenho do TFT
WiFiClient espClient;                                                           // Cliente TCP sobre Wi-Fi
PubSubClient mqtt(espClient);                                                   // Cliente MQTT sobre TCP

// --- ESTADOS DA MÁQUINA DE ESTADOS (COMPATÍVEL DESKTOP-v23) ---               // Enumeração das etapas do ciclo
enum EstadoEsteira {                                                            // Início do enum de estados
  PARADA,                                                                       // Máquina parada aguardando comando
  MUNICIANDO,                                                                   // Y1 avançado empurrando peça
  TRANSPORTANDO_ATE_SS1,                                                        // Deslocamento até SS1 (Ferramenta 01)
  DELAY_POS_SS1,                                                                // Atraso após detectar SS1
  FIXANDO_PECA,                                                                 // Y2 trava a peça lateralmente
  MARCANDO_PECA,                                                                // Y3 atua sobre a peça (Ferramenta 01)
  RECUANDO_MARCADOR,                                                            // Y3 recua antes de soltar Y2
  TRANSPORTANDO_ATE_SS2,                                                        // Deslocamento até SS2 (Impressora BC)
  IMPRIMINDO_BARRAS,                                                            // Aciona impressora de código de barras
  TRANSPORTANDO_ATE_SS3,                                                        // Deslocamento até SS3 (Saída/Palete)
  CAINDO_PALETE,                                                                // Animação da peça caindo no palete
  MANUAL_ANTIHORARIO,                                                           // Modo manual reverso (anti-horário)
  META_ATINGIDA                                                                 // Fim de lote com alerta ativo
};                                                                              // Fim do enum de estados

// --- FERRAMENTAS SELECIONÁVEIS PARA A ESTAÇÃO Y3 ---                          // Substitui a resistência de marcação
enum FerramentaY3 {                                                             // Enumeração das 3 ferramentas
  FERR_FURADEIRA = 0,                                                           // Furadeira (gira)
  FERR_LIXADEIRA = 1,                                                           // Lixadeira (gira)
  FERR_PULSADOR  = 2                                                            // Pulsador (avança e recua)
};                                                                              // Fim do enum de ferramentas

// --- VARIÁVEIS DE CONTROLE E PROCESSO ---                                     // Variáveis dinâmicas do sistema
EstadoEsteira estadoAtual   = PARADA;                                           // Estado inicial da máquina
bool sistemaAtivo           = false;                                            // Indica ciclo automático ligado
bool sentidoHorario         = true;                                             // Sentido atual (true = horário)
bool esteiraGirando         = false;                                            // Indica motor da esteira acionado
bool ledFimContagem         = false;                                            // Estado lógico do LED FIM no topo
bool piscaAlerta            = false;                                            // Alterna LED vermelho + buzzer
bool impressoraAtiva        = false;                                            // Estado da saída IMPRESSORA_BC
bool pecaTemBarcode         = false;                                            // Indica se a peça atual recebeu etiqueta
bool simSS1                 = false;                                            // Flag de pulso remoto em SS1
bool simSS2                 = false;                                            // Flag de pulso remoto em SS2 (impressora)
bool simSS3                 = false;                                            // Flag de pulso remoto em SS3 (saída)
unsigned long tPulsoSS1     = 0;                                                // Tempo de retenção visual de SS1
unsigned long tPulsoSS2     = 0;                                                // Tempo de retenção visual de SS2
unsigned long tPulsoSS3     = 0;                                                // Tempo de retenção visual de SS3
int  velocidadeMin          = 20;                                               // Velocidade mínima permitida (%)
int  velocidadeMax          = 90;                                               // Velocidade máxima permitida (%)
int  velocidadePct          = 35;                                               // Velocidade atual configurada (%)
int  offsetCorreia          = 0;                                                // Deslocamento das taliscas (px)
int  faseMotor              = 0;                                                // Fase de rotação do ícone do motor
int  ferramentaAtual        = FERR_FURADEIRA;                                   // Ferramenta ativa na estação Y3
int  faseFerramenta         = 0;                                                // Animação de giro/pulso da ferramenta
int  prevFerramenta         = -1;                                               // Cache da ferramenta desenhada no sinóptico
int  prevFaseFerramenta     = -1;                                               // Cache da animação da ferramenta
unsigned long tPassoFerramenta = 0;                                             // Temporizador da animação da ferramenta
unsigned long tPulsoDesliga    = 0;                                             // Feedback visual piscante DESLIGA (físico/app)
unsigned long tPulsoHorario    = 0;                                             // Feedback visual piscante LIGA H (físico/app)
unsigned long tPulsoAntiHor    = 0;                                             // Feedback visual piscante LIGA AH (físico/app)
unsigned long tPulsoReset      = 0;                                             // Feedback visual piscante RESET (físico/app)
int  prevBtnPisca[4]           = {-1, -1, -1, -1};                              // Cache do estado piscante dos botões
int  velocidadeFerrPct      = 70;                                               // Velocidade da ferramenta Y3 (0..100%)
int  prevVelFerr            = -1;                                               // Cache do bargraf da ferramenta
int  prevVelEstBar          = -1;                                               // Cache do bargraf da esteira
unsigned long tImpressoraAte   = 0;                                             // Fim do pulso da impressora BC (não bloqueante)
bool prevBtnEstado[4]       = {false, false, false, false};                     // Cache de sombreamento dos 4 botões
unsigned long contadorPecas = 0;                                                // Contador do lote atual
unsigned long totalPecas    = 0;                                                // Totalizador geral (zera só na config)
unsigned long metaPecas     = 10;                                               // Meta de peças do lote atual
int  pecasNoPalete          = 0;                                                // Quantidade desenhada no palete
int  posPecaX               = 48;                                               // Posição X atual da peça animada
int  posPecaY               = 134;                                              // Posição Y atual da peça animada

// --- TEMPOS DE PROCESSO CONFIGURÁVEIS (MS) ---                                // Temporizações ajustáveis
unsigned long tempoY1       = 1200;                                             // Duração de avanço do Y1
unsigned long tempoDelaySS1 = 1000;                                             // Atraso após acionamento de SS1
unsigned long tempoY2       = 1000;                                             // Tempo de fixação do Y2
unsigned long tempoY3       = 2500;                                             // Tempo de atuação do Y3
unsigned long tempoRecuoY3  = 800;                                              // Tempo de recuo do Y3
unsigned long tempoBarcode  = 1100;                                             // Tempo de acionamento da impressora BC
unsigned long tempoTransMun = 3000;                                             // Tempo visual de Y1 até SS1
unsigned long tempoTransPal = 3000;                                             // Tempo visual de Y3 até SS3

// --- VARIÁVEIS DA TELA DE CONFIGURAÇÃO ---                                    // Controle do menu local no TFT
bool modoConfig             = false;                                            // true quando na tela de configuração
int  itemConfig             = 0;                                                // Índice selecionado (0..16)
unsigned long tComboCfg     = 0;                                                // Cronômetro do combo de 3s
bool comboAtivo             = false;                                            // Flag de botões 39+40 pressionados
bool cfgPrecisaRedesenhar   = true;                                             // Solicita redesenho da tela config

// --- CACHE ANTI-FLICKER ---                                                   // Evita redesenhar o que não mudou
String prevHora             = "";                                               // Última hora desenhada
bool   prevWifi             = false;                                            // Último status Wi-Fi desenhado
int    prevEstado           = -1;                                               // Último estado desenhado
int    prevVel              = -1;                                               // Última velocidade desenhada
int    prevLedFim           = -1;                                               // Último estado do LED FIM
int    prevPiscaAlerta      = -1;                                               // Último estado do pisca do alerta
int    prevOperando         = -1;                                               // Último estado do triângulo atenção
unsigned long prevPecas     = 99999;                                            // Último contador de lote desenhado
unsigned long prevTotal     = 99999;                                            // Último totalizador geral desenhado
unsigned long prevMeta      = 99999;                                            // Última meta desenhada
int    prevPalete           = -1;                                               // Última qtd de caixas no palete
int    prevGirando          = -1;                                               // Último status de giro da correia
int    prevSentido          = -1;                                               // Último sentido de giro desenhado
int    prevOffsetCorreia    = -1;                                               // Último offset das taliscas
int    prevFaseMotor        = -1;                                               // Última fase visual do motor
int    prevY1 = -1, prevY2 = -1, prevY3 = -1;                                   // Últimos estados dos atuadores
int    prevS1 = -1, prevS2 = -1, prevS3 = -1;                                   // Últimos estados dos sensores
int    prevBC               = -1;                                               // Último estado da impressora BC
int    prevPecaX            = -1;                                               // Último X da peça animada
int    prevPecaY            = -1;                                               // Último Y da peça animada
bool   prevPecaVisivel      = false;                                            // Última visibilidade da peça
bool   prevPecaBarcode      = false;                                            // Última etiqueta na peça

// --- TEMPORIZADORES NÃO-BLOQUEANTES ---                                       // Controle de tempo via millis()
unsigned long tEstado       = 0;                                                // Marco de tempo do estado atual
unsigned long tPassoPeca    = 0;                                                // Marco de animação da peça
unsigned long tPassoCorreia = 0;                                                // Marco de animação da correia
unsigned long tWifiCheck    = 0;                                                // Intervalo de reconexão Wi-Fi
unsigned long tMqttCheck    = 0;                                                // Intervalo de reconexão MQTT
unsigned long tMqttPub      = 0;                                                // Intervalo de publicação MQTT
unsigned long tDisplay      = 0;                                                // Taxa de atualização do TFT
unsigned long tLedBlink     = 0;                                                // Pisca LED interno sem Wi-Fi
unsigned long tAlerta       = 0;                                                // Pisca alerta de fim de lote
unsigned long tDebounce[4]  = {0, 0, 0, 0};                                     // Debounce dos 4 botões físicos

// --- CORES COMPENSADAS PARA DISPLAY BGR565 (IGUAL AO DESKTOP-v23) ---         // Paleta ajustada para painel BGR
#define COR_FUNDO        0x0000                                                 // Preto (#000000)
#define COR_CARD         0x18E3                                                 // Cinza azulado escuro (cabeçalho)
#define COR_TITULO       0xFFE0                                                 // Ciano (#00FFFF) em BGR — bordas / ANTI-HOR
#define COR_VERDE        0x07E0                                                 // Verde vivo (#00FF00) — HORARIO / correia / ativo
#define COR_VERDE_ESCURO 0x0320                                                 // Verde escuro
#define COR_VERMELHO     0x001F                                                 // Vermelho vivo (#FF0000) em BGR — DESLIGA / PARADA
#define COR_AMARELO      0x07FF                                                 // Amarelo (#FFFF00) em BGR — PCS / alertas
#define COR_LARANJA_TFT  0x0320                                                 // Verde escuro (substitui rosa/magenta no TFT)
#define COR_CAIXA        0x047A                                                 // Papelão laranja/marrom em BGR
#define COR_BORDA_CX     0x018A                                                 // Borda escura da caixa em BGR
#define COR_FITA_CX      0x0333                                                 // Fita central da caixa em BGR
#define COR_MARROM       0x020C                                                 // Madeira do palete em BGR
#define COR_MARROM_ESC   0x0107                                                 // Contorno do palete em BGR
#define COR_BRANCO       0xFFFF                                                 // Branco puro
#define COR_CINZA        0x7BEF                                                 // Cinza médio
#define COR_PRATA        0xC618                                                 // Cinza claro metálico
#define COR_CINZA_ESC    0x39E7                                                 // Cinza escuro (esteira parada / cabeçotes)
#define COR_AZUL_AR      0xFF00                                                 // Azul claro conexões pneumáticas em BGR
#define COR_LENTE_OFF    0xD500                                                 // Azul ciano da lente do sensor em BGR
#define COR_SENSOR_BG    0x1947                                                 // Corpo escuro do sensor
#define COR_MOTOR        0x7800                                                 // Azul escuro em BGR565 (motor ativo)
#define COR_AZUL_BTN     0xF800                                                 // Azul industrial em BGR (LIGA AH)
#define COR_AZUL_ESCURO  0x7800                                                 // Sombra azul do botão em BGR
#define COR_VERM_ESCURO  0x0010                                                 // Sombra vermelha do botão em BGR
#define COR_AMAR_ESCURO  0x03F0                                                 // Sombra amarela do botão em BGR

// --- CORES ATUALIZADAS: BOTÕES, MSG DE FASE E ESTEIRA EM MOVIMENTO (BGR565) ---
#define COR_BTN_DES      0x001F                                                 // Vermelho puro em BGR565 (DES)
#define COR_BTN_H        0x07E0                                                 // Verde puro em BGR565 (H)
#define COR_BTN_AH       0xF800                                                 // Azul puro em BGR565 (AH)
#define COR_BTN_RST      0x07FF                                                 // Amarelo puro em BGR565 (RST)
#define COR_FASE_PARADA  0xC618                                                 // Prata (fase PARADA)
#define COR_FASE_ATIVA   0x07FF                                                 // Amarelo vivo (fase em ciclo)
#define COR_FASE_FIM     0x001F                                                 // Vermelho vivo (FIM DE LOTE)
#define COR_ESTEIRA_MOV  0x8400                                                 // Verde-azulado/petróleo escuro (esteira em movimento)
#define COR_RELOGIO      0xFC00                                                 // Azul vivo em BGR565 (relógio sobre fundo preto)

// --- POSIÇÕES FIXAS DOS SENSORES ---                                          // Centralização horizontal no TFT
#define CELULA1_X        140                                                    // Centro da célula de furação 01 (SS1 + Y2 + Y3)
#define POS_SS1_X        140                                                    // SS1 centrado com Y2 e Y3
#define POS_SS2_X        212                                                    // SS2 / Impressora BC à direita da célula 01
#define POS_SS3_X        248                                                    // SS3 no extremo direito da correia

// --- PROTÓTIPOS ---                                                           // Declaração prévia das funções
void controlarInversor(bool ligar, bool horario, int velPct);                   // Aciona saídas do inversor WEG
void desligarAtuadores();                                                       // Desliga Y1, Y2, Y3 e impressora
void atualizarAlertaFim();                                                      // Gerencia pisca LED + buzzer
void desenharLedAlertaPalete(bool visivel, bool ligado);                        // Desenha LED vermelho no palete
void desenharSimboloAtencao(bool ativo);                                        // Desenha triângulo laranja com !
void desenharTotalizador(unsigned long total);                                  // Desenha contador totalizador
void atualizarMaquinaEstados();                                                 // Lógica principal do ciclo
void aplicarNovaMeta(long novaMeta);                                            // Valida e aplica nova meta
void lerBotoes();                                                               // Leitura dos botões físicos
void gerenciarWiFi();                                                           // Mantém conexão Wi-Fi ativa
void gerenciarMQTT();                                                           // Mantém conexão MQTT ativa
void publicarStatusMQTT();                                                      // Envia JSON de telemetria
void callbackMQTT(char* topic, byte* payload, unsigned int length);             // Trata comandos vindos do app
void desenharCilindroH(int x, int y, int w, int h, bool ativo);                 // Desenha cilindro horizontal
void desenharCilindroV(int x, int y, int w, int h, bool ativo);                 // Desenha cilindro vertical
void desenharMagazineY1();                                                       // Magazine de peças sobre Y1
void desenharSuporteSensor(int sx);                                             // Suporte vertical individual do sensor
void desenharSuportesDiscretos();                                               // Suportes discretos para sensores e atuadores
void desenharBargrafVertical(int x, int y, int w, int h, int pct, uint16_t cor, const char* lbl); // Bargraf vertical
void desenharY1(int y1);                                                        // Desenha atuador Y1
void desenharY2(int y2);                                                        // Desenha atuador Y2 duplo
void desenharY3(int y3);                                                        // Desenha atuador Y3 (Ponteira)
void desenharImpressoraBC(bool ativa);                                          // Desenha impressora compacta em SS2
void desenharFeixeSensor(int cx, bool ativo);                                   // Desenha feixe óptico vertical
void desenharSensorIndustrial(int cx, bool caboEsq, const char* lbl, bool at);  // Desenha corpo e lente do sensor
void desenharMotorRedutor(bool girando, bool horario, int fase);                // Desenha motoredutor esquerdo
void desenharCorreiaAnimada(bool girando, int offset);                          // Desenha correia e rolos
void desenharPalete();                                                          // Desenha base do palete
void desenharBotaoIndustrial(int x, int y, int w, int h, uint16_t corBase, uint16_t corSombra, uint16_t corTexto, const char* lbl, bool acionado); // Botão quadrado industrial
void desenharSimboloFerramenta(int ferr);                                       // Símbolo da ferramenta no canto sup. direito
String nomeFerramenta(int ferr);                                                // Nome curto da ferramenta selecionada
void desenharInterfaceFixa();                                                   // Desenha molduras e botões fixos
void desenharPilhaPalete(int qtd);                                              // Desenha caixas empilhadas
void desenharCaixa(int x, int y, int w, int h, bool comBarcode);                // Desenha caixa (com ou sem etiqueta)
void desenharTelaConfig();                                                      // Desenha menu de configuração
void restaurarElementosSobrepostos(int rx, int ry, int rw, int rh);             // Redesenha itens atrás da peça
void atualizarDisplay();                                                        // Atualiza apenas áreas alteradas
void invalidarCacheDisplay();                                                   // Força redesenho completo
String nomeEstado(EstadoEsteira est);                                           // Converte enum para texto compatível

// =============================================================================
// SETUP                                                                        // Inicialização de hardware e rede
// =============================================================================
void setup() {                                                                  // Executado uma vez ao ligar
  Serial.begin(115200);                                                         // Inicia porta serial para debug

  pinMode(LED_BUILTIN, OUTPUT);                                                 // LED interno de status Wi-Fi
  pinMode(LED_FIM_CONT, OUTPUT);                                                // LED vermelho de fim de lote
  pinMode(BUZZER_PIN, OUTPUT);                                                  // Pino do buzzer de alerta
  pinMode(IMPRESSORA_BC, OUTPUT);                                               // Saída da impressora de barras
  digitalWrite(LED_FIM_CONT, LOW);                                              // Inicia LED externo apagado
  digitalWrite(BUZZER_PIN, LOW);                                                // Inicia buzzer em silêncio
  digitalWrite(IMPRESSORA_BC, LOW);                                             // Inicia impressora desligada

  pinMode(BTN_DESLIGA, INPUT_PULLUP);                                           // Botão Desliga com pull-up
  pinMode(BTN_HORARIO, INPUT_PULLUP);                                           // Botão Horário com pull-up
  pinMode(BTN_ANTIHOR, INPUT_PULLUP);                                           // Botão Anti-horário com pull-up
  pinMode(BTN_RESET,   INPUT_PULLUP);                                           // Botão Reset com pull-up

  pinMode(SENSOR_SS1, INPUT_PULLUP);                                            // Entrada sensor SS1 com pull-up
  pinMode(SENSOR_SS2, INPUT_PULLUP);                                            // Entrada sensor SS2 com pull-up
  pinMode(SENSOR_SS3, INPUT_PULLUP);                                            // Entrada sensor SS3 com pull-up

  pinMode(INV_HORARIO, OUTPUT);                                                 // Saída sentido horário inversor
  pinMode(INV_ANTIHOR, OUTPUT);                                                 // Saída sentido reverso inversor
  pinMode(INV_VEL_PWM, OUTPUT);                                                 // Saída PWM velocidade inversor

  pinMode(ATUADOR_Y1, OUTPUT);                                                  // Saída válvula Y1
  pinMode(ATUADOR_Y2, OUTPUT);                                                  // Saída válvula Y2
  pinMode(ATUADOR_Y3, OUTPUT);                                                  // Saída válvula Y3

  controlarInversor(false, true, 0);                                            // Garante esteira desligada
  desligarAtuadores();                                                          // Garante cilindros recuados

  spiDisplay.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);                       // Inicializa barramento SPI
  tft.init(240, 320);                                                           // Inicializa TFT 240x320
  tft.setRotation(1);                                                           // Orientação paisagem (320x240)
  // tft.invertDisplay(false);                                                  // Descomente se TODAS cores inverterem
  tft.setSPISpeed(20000000);                                                    // Clock SPI em 20 MHz
  tft.fillScreen(COR_FUNDO);                                                    // Limpa a tela em preto

  desenharInterfaceFixa();                                                      // Desenha estrutura fixa da IHM

  WiFi.mode(WIFI_STA);                                                          // Configura Wi-Fi como estação
  WiFi.begin(WIFI_SSID, WIFI_PASS);                                             // Inicia conexão à rede Wi-Fi

  configTime(GMT_OFFSET, DAYLIGHT_OFF, NTP_SERVER);                             // Configura sincronismo NTP

  mqtt.setServer(MQTT_BROKER, MQTT_PORT);                                       // Define broker e porta MQTT
  mqtt.setBufferSize(640);                                                      // Amplia buffer para JSON v23
  mqtt.setCallback(callbackMQTT);                                               // Registra callback de mensagens
}                                                                               // Fim do setup

// =============================================================================
// LOOP PRINCIPAL                                                               // Ciclo contínuo não-bloqueante
// =============================================================================
void loop() {                                                                   // Executado continuamente
  gerenciarWiFi();                                                              // Monitora e reconecta Wi-Fi
  gerenciarMQTT();                                                              // Monitora e processa MQTT
  lerBotoes();                                                                  // Lê botoeiras físicas

  EstadoEsteira estadoAnterior = estadoAtual;                                   // Salva estado antes da lógica

  if (!modoConfig) {                                                            // Se estiver em modo operação
    atualizarMaquinaEstados();                                                  // Executa ciclo da esteira
  } else {                                                                      // Se estiver em modo configuração
    controlarInversor(false, true, 0);                                          // Mantém esteira parada
    desligarAtuadores();                                                        // Mantém atuadores desligados
  }                                                                             // Fim do if modoConfig

  atualizarAlertaFim();                                                         // Atualiza LED e buzzer de lote

  if (millis() - tDisplay >= 55) {                                              // Atualiza tela a cada ~55ms
    tDisplay = millis();                                                        // Atualiza timestamp do display
    if (modoConfig) {                                                           // Se estiver na tela config
      if (cfgPrecisaRedesenhar) {                                               // Só redesenha se houve alteração
        desenharTelaConfig();                                                   // Desenha menu de configuração
        cfgPrecisaRedesenhar = false;                                           // Limpa flag de redesenho
      }                                                                         // Fim do redesenho config
    } else {                                                                    // Se estiver na tela operação
      atualizarDisplay();                                                       // Atualiza elementos modificados
    }                                                                           // Fim da seleção de tela
  }                                                                             // Fim do temporizador de tela

  if (estadoAtual != estadoAnterior || (millis() - tMqttPub >= 350)) {          // Publica na troca ou a cada 350ms
    tMqttPub = millis();                                                        // Atualiza timestamp MQTT
    publicarStatusMQTT();                                                       // Envia status JSON ao broker
  }                                                                             // Fim da publicação MQTT
}                                                                               // Fim do loop

// =============================================================================
// APLICA NOVA META DE PEÇAS                                                    // Atualiza meta pelo app ou botão
// =============================================================================
void aplicarNovaMeta(long novaMeta) {                                           // Recebe valor desejado
  if (novaMeta < 1) novaMeta = 1;                                               // Limite mínimo de 1 peça
  if (novaMeta > 9999) novaMeta = 9999;                                         // Limite máximo de 9999 peças
  metaPecas = (unsigned long)novaMeta;                                          // Grava nova meta de lote

  if (estadoAtual == META_ATINGIDA && contadorPecas < metaPecas) {              // Se aumentou meta após estouro
    ledFimContagem = false;                                                     // Apaga LED de fim de contagem
    piscaAlerta = false;                                                        // Interrompe pisca do alerta
    noTone(BUZZER_PIN);                                                         // Desliga aviso sonoro
    digitalWrite(LED_FIM_CONT, LOW);                                            // Desliga LED físico
    estadoAtual = PARADA;                                                       // Libera máquina para continuar
  }                                                                             // Fim da liberação de alerta

  prevMeta = 99999;                                                             // Força atualização de PCS no TFT
  if (modoConfig) cfgPrecisaRedesenhar = true;                                  // Atualiza menu se estiver aberto
}                                                                               // Fim de aplicarNovaMeta

// =============================================================================
// ALERTA VISUAL E SONORO (LED VERMELHO + BUZZER)                               // Sinaliza lote concluído
// =============================================================================
void atualizarAlertaFim() {                                                     // Chamada em todo loop
  if (estadoAtual == META_ATINGIDA && !modoConfig) {                            // Se meta atingida fora da config
    if (millis() - tAlerta >= 450) {                                            // Alterna a cada 450ms
      tAlerta = millis();                                                       // Reinicia cronômetro do pisca
      piscaAlerta = !piscaAlerta;                                               // Inverte estado aceso/apagado
      digitalWrite(LED_FIM_CONT, piscaAlerta ? HIGH : LOW);                     // Atualiza LED físico externo
      if (piscaAlerta) tone(BUZZER_PIN, 2000);                                  // Emite bip de 2 kHz no buzzer
      else noTone(BUZZER_PIN);                                                  // Silencia o buzzer
    }                                                                           // Fim do temporizador 450ms
  } else {                                                                      // Se não estiver em fim de lote
    if (piscaAlerta) {                                                          // Se alerta ainda estava ativo
      piscaAlerta = false;                                                      // Reseta flag do pisca
      noTone(BUZZER_PIN);                                                       // Garante buzzer desligado
      digitalWrite(LED_FIM_CONT, LOW);                                          // Garante LED apagado
    }                                                                           // Fim do reset do alerta
    digitalWrite(LED_FIM_CONT, ledFimContagem ? HIGH : LOW);                    // Mantém LED coerente com flag
  }                                                                             // Fim do if META_ATINGIDA
}                                                                               // Fim de atualizarAlertaFim

void desenharLedAlertaPalete(bool visivel, bool ligado) {                       // LED de fim na base do palete (sem tocar em SS3)
  if (!visivel) {                                                               // Se alerta estiver oculto
    tft.fillRect(262, 190, 53, 15, COR_FUNDO);                                  // Limpa apenas x=262..314, y=190..204 (longe de SS3)
    desenharPalete();                                                           // Restaura base do palete
    return;                                                                     // Sai da função
  }                                                                             // Fim do modo oculto

  // Faixa de alerta sobre a base do palete (x=262..314, y=190..204): fora de SS3 (<=256) e das caixas (<=189)
  tft.fillRoundRect(262, 190, 53, 15, 2, COR_CARD);                             // Fundo escuro de alto contraste
  tft.drawRoundRect(262, 190, 53, 15, 2, ligado ? COR_VERMELHO : COR_AMARELO);  // Borda piscante
  uint16_t corLed = ligado ? COR_VERMELHO : COR_CINZA_ESC;                      // Vermelho aceso / escuro apagado
  tft.fillCircle(269, 197, 3, corLed);                                          // LED indicador de fim
  tft.drawCircle(269, 197, 3, COR_BRANCO);                                      // Borda branca do LED
  tft.setTextColor(ligado ? COR_VERMELHO : COR_AMARELO, COR_CARD);              // Cor alternada
  tft.setTextSize(1);                                                           // Fonte compacta
  tft.setCursor(276, 194);                                                      // Ao lado do LED
  tft.print("FIM LT");                                                          // Inscrição compacta Fim de Lote
}                                                                               // Fim de desenharLedAlertaPalete

// =============================================================================
// TOTALIZADOR (ACIMA) E SÍMBOLO DE ATENÇÃO LARANJA (ABAIXO)                    // Elementos do canto sup. esquerdo
// =============================================================================
void desenharTotalizador(unsigned long total) {                                 // Totalizador ao lado do magazine
  tft.fillRect(60, 56, 62, 12, COR_FUNDO);                                      // Limpa área ao lado do magazine
  tft.setTextColor(COR_TITULO, COR_FUNDO);                                      // Texto em ciano
  tft.setTextSize(1);                                                           // Fonte tamanho padrão
  tft.setCursor(60, 58);                                                        // Alinhado ao topo do magazine
  tft.print("TOT:" + String(total));                                            // Exibe total acumulado de peças
}                                                                               // Fim de desenharTotalizador

void desenharSimboloAtencao(bool ativo) {                                       // Símbolo de produção alinhado em y=52
  int ax = 242, ay = 52;                                                        // Mesmo topo (y=52) do mag, Y3 e ícone da ferr.
  tft.fillRect(ax, ay, 28, 28, COR_FUNDO);                                      // Limpa área do símbolo
  if (!ativo) return;                                                           // Sai se máquina estiver parada
  tft.fillTriangle(ax + 14, ay + 1, ax + 1, ay + 26, ax + 27, ay + 26, COR_AMARELO); // Triângulo amarelo
  tft.drawTriangle(ax + 14, ay + 1, ax + 1, ay + 26, ax + 27, ay + 26, COR_BRANCO);  // Contorno branco
  tft.fillRect(ax + 13, ay + 9, 2, 9, COR_FUNDO);                               // Haste do !
  tft.fillRect(ax + 13, ay + 21, 2, 2, COR_FUNDO);                              // Ponto do !
}                                                                               // Fim de desenharSimboloAtencao

// =============================================================================
// CONTROLE DO INVERSOR E ATUADORES                                             // Camada de acionamento de I/O
// =============================================================================
void controlarInversor(bool ligar, bool horario, int velPct) {                  // Controla direção e velocidade
  esteiraGirando = ligar;                                                       // Atualiza flag global de giro
  int velLimitada = constrain(velPct, velocidadeMin, velocidadeMax);            // Restringe entre mín e máx
  int pwmVal = map(velLimitada, 0, 100, 0, 255);                                // Converte % para PWM 8 bits
  if (!ligar) {                                                                 // Se comando for desligar
    digitalWrite(INV_HORARIO, LOW);                                             // Desliga saída horária
    digitalWrite(INV_ANTIHOR, LOW);                                             // Desliga saída anti-horária
    analogWrite(INV_VEL_PWM, 0);                                                // Zera referência PWM
  } else if (horario) {                                                         // Se giro horário
    digitalWrite(INV_ANTIHOR, LOW);                                             // Garante intertravamento
    digitalWrite(INV_HORARIO, HIGH);                                            // Ativa saída horária
    analogWrite(INV_VEL_PWM, pwmVal);                                           // Aplica velocidade PWM
  } else {                                                                      // Se giro anti-horário
    digitalWrite(INV_HORARIO, LOW);                                             // Garante intertravamento
    digitalWrite(INV_ANTIHOR, HIGH);                                            // Ativa saída anti-horária
    analogWrite(INV_VEL_PWM, pwmVal);                                           // Aplica velocidade PWM
  }                                                                             // Fim do acionamento do inversor
}                                                                               // Fim de controlarInversor

void desligarAtuadores() {                                                      // Recua cilindros e desliga BC
  digitalWrite(ATUADOR_Y1, LOW);                                                // Desliga válvula Y1
  digitalWrite(ATUADOR_Y2, LOW);                                                // Desliga válvula Y2
  digitalWrite(ATUADOR_Y3, LOW);                                                // Desliga válvula Y3
  digitalWrite(IMPRESSORA_BC, LOW);                                             // Desliga impressora de barras
  impressoraAtiva = false;                                                      // Atualiza flag visual da impressora
}                                                                               // Fim de desligarAtuadores

void invalidarCacheDisplay() {                                                  // Força atualização integral
  prevHora = ""; prevEstado = -1; prevVel = -1; prevLedFim = -1;                // Invalida cabeçalho e status
  prevPiscaAlerta = -1; prevOperando = -1;                                      // Invalida alerta e triângulo
  prevPecas = 99999; prevTotal = 99999; prevMeta = 99999; prevPalete = -1;      // Invalida contadores e palete
  prevGirando = -1; prevSentido = -1; prevOffsetCorreia = -1; prevFaseMotor = -1;// Invalida motor e correia
  prevY1 = -1; prevY2 = -1; prevY3 = -1; prevBC = -1;                           // Invalida atuadores e impressora
  prevS1 = -1; prevS2 = -1; prevS3 = -1;                                        // Invalida sensores
  prevPecaX = -1; prevPecaY = -1; prevPecaVisivel = false; prevPecaBarcode = false; // Invalida peça animada
  prevFerramenta = -1; prevFaseFerramenta = -1;                                 // Invalida ícone/animação da ferramenta
  prevVelFerr = -1; prevVelEstBar = -1;                                         // Invalida bargrafs verticais
  for (int i = 0; i < 4; i++) { prevBtnEstado[i] = false; prevBtnPisca[i] = -1; }   // Força redesenho dos 4 botões
}                                                                               // Fim de invalidarCacheDisplay

// =============================================================================
// MÁQUINA DE ESTADOS (SOMENTE SENSORES REAIS OU PULSO REMOTO MQTT)             // Sequenciamento automático
// =============================================================================
void atualizarMaquinaEstados() {                                                // Executa transição de estados
  bool ss1Acionado = (digitalRead(SENSOR_SS1) == LOW) || simSS1;                // Lê SS1 físico ou remoto
  bool ss2Acionado = (digitalRead(SENSOR_SS2) == LOW) || simSS2;                // Lê SS2 (impressora) físico ou remoto
  bool ss3Acionado = (digitalRead(SENSOR_SS3) == LOW) || simSS3;                // Lê SS3 (saída) físico ou remoto
  simSS1 = false;                                                               // Consome pulso remoto de SS1
  simSS2 = false;                                                               // Consome pulso remoto de SS2
  simSS3 = false;                                                               // Consome pulso remoto de SS3

  unsigned long agora = millis();                                               // Captura tempo atual
  unsigned long intervaloCorreia = map(constrain(velocidadePct, velocidadeMin, velocidadeMax), 0, 100, 180, 25); // Velocidade visual da correia

  // Pulso não-bloqueante da impressora de código de barras (funciona com a esteira em movimento)
  if (impressoraAtiva && (agora >= tImpressoraAte)) {                           // Encerra pulso ao atingir tempoBarcode
    impressoraAtiva = false;                                                    // Apaga indicador visual da impressora
    digitalWrite(IMPRESSORA_BC, LOW);                                           // Desliga saída física da impressora BC
  }                                                                             // Fim do controle não-bloqueante BC

  // Animação contínua da ferramenta Y3 conforme velocidadeFerrPct
  unsigned long intervaloFerr = map(constrain(velocidadeFerrPct, 10, 100), 10, 100, 260, 45);
  if (digitalRead(ATUADOR_Y3) == HIGH && (agora - tPassoFerramenta >= intervaloFerr)) { // Atualiza pela velocidade da ferramenta
    tPassoFerramenta = agora;                                                   // Atualiza timestamp
    faseFerramenta = (faseFerramenta + 1) % 4;                                  // Avança fase de giro/pulso
  }                                                                             // Fim da animação da ferramenta

  if (esteiraGirando && (agora - tPassoCorreia >= intervaloCorreia)) {          // Se correia precisa avançar
    tPassoCorreia = agora;                                                      // Atualiza marco da correia
    if (sentidoHorario) {                                                       // Movimento para direita
      offsetCorreia = (offsetCorreia + 2) % 16;                                 // Avança taliscas
      faseMotor = (faseMotor + 1) % 4;                                          // Gira motor no sentido horário
    } else {                                                                    // Movimento para esquerda
      offsetCorreia = (offsetCorreia + 14) % 16;                                // Recua taliscas
      faseMotor = (faseMotor + 3) % 4;                                          // Gira motor no sentido reverso
    }                                                                           // Fim da direção visual
  }                                                                             // Fim do avanço visual

  if (!sistemaAtivo && estadoAtual != META_ATINGIDA) {                          // Se desligado fora do fim lote
    estadoAtual = PARADA;                                                       // Mantém em PARADA
    controlarInversor(false, sentidoHorario, 0);                                // Para motor
    desligarAtuadores();                                                        // Recua cilindros e desliga BC
    return;                                                                     // Sai da máquina de estados
  }                                                                             // Fim da verificação de parada

  switch (estadoAtual) {                                                        // Avalia estado atual
    case PARADA:                                                                // Estado inicial parado
      if (sistemaAtivo) {                                                       // Se usuário acionou partida
        ledFimContagem = false;                                                 // Limpa LED de fim de lote
        noTone(BUZZER_PIN);                                                     // Garante buzzer desligado
        if (!sentidoHorario) {                                                  // Se pediu anti-horário
          desligarAtuadores();                                                  // Garante cilindros recuados
          estadoAtual = MANUAL_ANTIHORARIO;                                     // Vai para modo reverso manual
          controlarInversor(true, false, velocidadePct);                        // Liga motor em reverso
        } else {                                                                // Se pediu modo horário automático
          if (contadorPecas >= metaPecas) {                                     // Se lote anterior já acabou
            contadorPecas = 0;                                                  // Reinicia contador do lote
            pecasNoPalete = 0;                                                  // Esvazia pilha visual do palete
          }                                                                     // Fim do reset de novo lote
          estadoAtual = MUNICIANDO;                                             // Inicia etapa de municiamento
          tEstado = agora;                                                      // Marca início de Y1
          digitalWrite(ATUADOR_Y1, HIGH);                                       // Avança cilindro Y1
          controlarInversor(false, true, 0);                                    // Esteira parada durante Y1
          pecaTemBarcode = false;                                               // Nova peça ainda sem etiqueta
          posPecaX = 48;                                                        // Posição inicial X da peça
          posPecaY = 134;                                                       // Posição inicial Y da peça
        }                                                                       // Fim do modo horário
      }                                                                         // Fim do sistemaAtivo
      break;                                                                    // Fim de PARADA

    case MUNICIANDO:                                                            // Etapa de empurrar peça
      if (agora - tEstado >= tempoY1) {                                         // Aguarda tempo configurado Y1
        digitalWrite(ATUADOR_Y1, LOW);                                          // Recua cilindro Y1
        controlarInversor(true, true, velocidadePct);                           // Liga esteira em sentido horário
        tEstado = agora;                                                        // Marca início do transporte
        estadoAtual = TRANSPORTANDO_ATE_SS1;                                    // Vai até sensor SS1
      }                                                                         // Fim do tempo de Y1
      break;                                                                    // Fim de MUNICIANDO

    case TRANSPORTANDO_ATE_SS1: {                                               // Transporte até Ferramenta 01
      unsigned long dt = agora - tEstado;                                       // Tempo decorrido no trecho
      int novoX = 48 + (int)((min(dt, tempoTransMun) * ((unsigned long)(CELULA1_X - 9) - 48UL)) / max(tempoTransMun, 100UL)); // Interpola X até célula 01
      posPecaX = novoX;                                                         // Atualiza X da peça
      if (ss1Acionado) {                                                        // Aguarda sinal real/remoto SS1
        posPecaX = CELULA1_X - 9;                                               // Alinha peça centrada em SS1/Y2/Y3
        tEstado = agora;                                                        // Marca início do delay pós-SS1
        estadoAtual = DELAY_POS_SS1;                                            // Avança para delay de parada
      }                                                                         // Fim da detecção de SS1
      break;                                                                    // Fim de TRANSPORTANDO_ATE_SS1
    }                                                                           // Fim do escopo

    case DELAY_POS_SS1:                                                         // Atraso antes de parar no Y3
      if (agora - tEstado >= tempoDelaySS1) {                                   // Aguarda tempo após SS1
        controlarInversor(false, true, 0);                                      // Para esteira para fixação
        digitalWrite(ATUADOR_Y2, HIGH);                                         // Avança fixação dupla Y2
        tEstado = agora;                                                        // Marca início de Y2
        estadoAtual = FIXANDO_PECA;                                             // Avança para fixação
      }                                                                         // Fim do delay pós-SS1
      break;                                                                    // Fim de DELAY_POS_SS1

    case FIXANDO_PECA:                                                          // Etapa de fixação lateral
      if (agora - tEstado >= tempoY2) {                                         // Aguarda tempo de estabilização Y2
        digitalWrite(ATUADOR_Y3, HIGH);                                         // Desce Ferramenta 01 (Y3)
        tEstado = agora;                                                        // Marca início da atuação
        estadoAtual = MARCANDO_PECA;                                            // Avança para atuação
      }                                                                         // Fim do tempo de Y2
      break;                                                                    // Fim de FIXANDO_PECA

    case MARCANDO_PECA:                                                         // Etapa de atuação Ferramenta 01
      if (agora - tEstado >= tempoY3) {                                         // Aguarda tempo de atuação Y3
        digitalWrite(ATUADOR_Y3, LOW);                                          // Recua Ferramenta 01 (Y3)
        tEstado = agora;                                                        // Marca início do recuo de Y3
        estadoAtual = RECUANDO_MARCADOR;                                        // Avança para etapa de recuo
      }                                                                         // Fim do tempo de Y3
      break;                                                                    // Fim de MARCANDO_PECA

    case RECUANDO_MARCADOR:                                                     // Garante Y3 fora antes de soltar
      if (agora - tEstado >= tempoRecuoY3) {                                    // Aguarda recuo total de Y3
        digitalWrite(ATUADOR_Y2, LOW);                                          // Solta fixação dupla Y2
        controlarInversor(true, true, velocidadePct);                           // Religa esteira sentido horário
        tEstado = agora;                                                        // Marca início até SS2
        estadoAtual = TRANSPORTANDO_ATE_SS2;                                    // Vai até impressora de barras (SS2)
      }                                                                         // Fim do tempo de recuo Y3
      break;                                                                    // Fim de RECUANDO_MARCADOR

    case TRANSPORTANDO_ATE_SS2: {                                               // Fluxo contínuo até SS3, marcando em SS2 SEM parar
      controlarInversor(true, true, velocidadePct);                             // Garante esteira sempre girando
      unsigned long dt = agora - tEstado;                                       // Tempo total desde saída da célula 01
      unsigned long xIni = (unsigned long)(CELULA1_X - 9);                      // Posição X inicial (131)
      unsigned long xFim = (unsigned long)(POS_SS3_X - 9);                      // Posição X final em SS3 (239)
      int novoX = (int)(xIni + (min(dt, tempoTransPal) * (xFim - xIni)) / max(tempoTransPal, 200UL)); // Movimento linear contínuo
      posPecaX = novoX;                                                         // Atualiza X da peça sem pausas
      if (ss2Acionado || (!pecaTemBarcode && posPecaX >= (POS_SS2_X - 9))) {    // Passou por SS2: marca BC e NÃO para
        impressoraAtiva = true;                                                 // Liga indicador visual da impressora
        digitalWrite(IMPRESSORA_BC, HIGH);                                      // Aciona saída física da impressora BC
        tImpressoraAte = agora + tempoBarcode;                                  // Temporiza desligamento sem parar esteira
        pecaTemBarcode = true;                                                  // Grava código de barras na peça
        estadoAtual = TRANSPORTANDO_ATE_SS3;                                    // Continua imediatamente até SS3
      }                                                                         // Fim da marcação em SS2
      break;                                                                    // Fim de TRANSPORTANDO_ATE_SS2
    }                                                                           // Fim do escopo

    case IMPRIMINDO_BARRAS: {                                                   // Compatibilidade: nunca para aqui
      controlarInversor(true, true, velocidadePct);                             // Mantém esteira girando
      estadoAtual = TRANSPORTANDO_ATE_SS3;                                      // Avança direto para SS3
      break;                                                                    // Fim de IMPRIMINDO_BARRAS
    }                                                                           // Fim do escopo

    case TRANSPORTANDO_ATE_SS3: {                                               // Continua movimento suave até SS3
      controlarInversor(true, true, velocidadePct);                             // Garante esteira girando sem parar
      unsigned long dt = agora - tEstado;                                       // Mesmo tEstado contínuo (sem salto/pausa)
      unsigned long xIni = (unsigned long)(CELULA1_X - 9);                      // Posição X inicial (131)
      unsigned long xFim = (unsigned long)(POS_SS3_X - 9);                      // Posição X final em SS3 (239)
      int novoX = (int)(xIni + (min(dt, tempoTransPal) * (xFim - xIni)) / max(tempoTransPal, 200UL)); // Continua movimento linear
      posPecaX = novoX;                                                         // Atualiza X da peça já marcada com BC
      if (ss3Acionado) {                                                        // Aguarda sinal real/remoto SS3
        pecaTemBarcode = true;                                                  // Garante barcode mantido até o palete
        posPecaX = 252;                                                         // Posiciona peça na saída
        contadorPecas++;                                                        // Incrementa contador do lote
        totalPecas++;                                                           // Incrementa totalizador geral
        controlarInversor(false, true, 0);                                      // Para esteira para queda no palete
        tEstado = agora;                                                        // Marca início da animação queda
        estadoAtual = CAINDO_PALETE;                                            // Vai para empilhamento
      }                                                                         // Fim da detecção de SS3
      break;                                                                    // Fim de TRANSPORTANDO_ATE_SS3
    }                                                                           // Fim do escopo

    case CAINDO_PALETE:                                                         // Peça descendo até o palete
      if (agora - tPassoPeca >= 40) {                                           // Passo de animação a cada 40ms
        tPassoPeca = agora;                                                     // Atualiza marco da peça
        int slot = pecasNoPalete % 8;                                           // Posição na pilha visual (2x4)
        int col = slot % 2;                                                     // Coluna 0 (esq) ou 1 (dir)
        int row = slot / 2;                                                     // Fileira vertical (0..3)
        int destinoX = (col == 0) ? 269 : 289;                                  // Alinhado às colunas da pilha sobre o palete
        int destinoY = 166 - (row * 25);                                        // row 0: 166..189 (sobre prancha y=190)
        if (posPecaX < destinoX) posPecaX = min(posPecaX + 3, destinoX);       // Sai do fim da correia até a coluna
        if (posPecaY > destinoY) {                                              // Camadas superiores sobem livremente
          posPecaY = max(posPecaY - 3, destinoY);
        } else if (posPecaY < destinoY && posPecaX >= 258) {                    // Desce somente após liberar rolo e SS3
          posPecaY = min(posPecaY + 3, destinoY);
        }
      }                                                                         // Fim do passo de queda
      if (agora - tEstado >= 850) {                                             // Fim da queda após 850ms
        pecasNoPalete = contadorPecas;                                          // Atualiza pilha desenhada
        if (contadorPecas >= metaPecas) {                                       // Verifica se atingiu a meta
          sistemaAtivo = false;                                                 // Para operação automática
          ledFimContagem = true;                                                // Acende indicador FIM
          piscaAlerta = true;                                                   // Inicia LED vermelho piscando
          tAlerta = agora;                                                      // Marca início do pisca
          tone(BUZZER_PIN, 2000);                                               // Dispara primeiro bip sonoro
          controlarInversor(false, true, 0);                                    // Desliga motor
          desligarAtuadores();                                                  // Desliga atuadores
          estadoAtual = META_ATINGIDA;                                          // Entra em estado de alerta
        } else {                                                                // Ainda faltam peças no lote
          digitalWrite(ATUADOR_Y1, HIGH);                                       // Aciona Y1 para próxima peça
          tEstado = agora;                                                      // Marca início de Y1
          pecaTemBarcode = false;                                               // Próxima peça inicia sem etiqueta
          posPecaX = 48;                                                        // Reposiciona peça no início X
          posPecaY = 134;                                                       // Reposiciona peça no início Y
          estadoAtual = MUNICIANDO;                                             // Reinicia ciclo automático
        }                                                                       // Fim do teste de meta
      }                                                                         // Fim do tempo de queda
      break;                                                                    // Fim de CAINDO_PALETE

    case MANUAL_ANTIHORARIO:                                                    // Operação reversa manual
      desligarAtuadores();                                                      // Não permite atuadores no reverso
      if (!sistemaAtivo || sentidoHorario) {                                    // Se desligou ou trocou sentido
        estadoAtual = PARADA;                                                   // Volta para PARADA
        controlarInversor(false, true, 0);                                      // Desliga motor
      } else {                                                                  // Enquanto mantiver reverso
        if (agora - tPassoPeca >= intervaloCorreia) {                           // Ritmo da correia
          tPassoPeca = agora;                                                   // Atualiza marco
          if (posPecaX > 48) posPecaX -= 2;                                     // Move peça de volta à esquerda
        }                                                                       // Fim do passo reverso
        controlarInversor(true, false, velocidadePct);                          // Mantém motor em reverso
      }                                                                         // Fim do reverso ativo
      break;                                                                    // Fim de MANUAL_ANTIHORARIO

    case META_ATINGIDA:                                                         // Aguarda retirada do palete
      controlarInversor(false, true, 0);                                        // Mantém esteira parada
      desligarAtuadores();                                                      // Mantém atuadores desligados
      ledFimContagem = true;                                                    // Mantém alerta de fim ativo
      break;                                                                    // Fim de META_ATINGIDA
  }                                                                             // Fim do switch de estados
}                                                                               // Fim de atualizarMaquinaEstados

// =============================================================================
// BOTÕES + COMBO DE 3 SEGUNDOS PARA TELA DE CONFIGURAÇÃO                       // Interface física local
// =============================================================================
void ajustarValorConfig(int delta) {                                            // Ajusta item selecionado (+/-)
  switch (itemConfig) {                                                         // Seleciona parâmetro ativo
    case 0: tempoY1       = constrain((long)tempoY1 + delta * 100, 200, 15000); break; // Ajusta Y1 em 0,1s
    case 1: tempoY2       = constrain((long)tempoY2 + delta * 100, 200, 15000); break; // Ajusta Y2 em 0,1s
    case 2: tempoY3       = constrain((long)tempoY3 + delta * 100, 200, 15000); break; // Ajusta Y3 em 0,1s
    case 3: tempoRecuoY3  = constrain((long)tempoRecuoY3 + delta * 100, 200, 15000); break; // Ajusta recuo Y3
    case 4: tempoDelaySS1 = constrain((long)tempoDelaySS1 + delta * 100, 100, 15000); break; // Ajusta delay SS1
    case 5: tempoBarcode  = constrain((long)tempoBarcode + delta * 100, 200, 15000); break; // Ajusta impressora BC
    case 6: tempoTransMun = constrain((long)tempoTransMun + delta * 200, 500, 20000); break; // Ajusta trans. 1
    case 7: tempoTransPal = constrain((long)tempoTransPal + delta * 200, 500, 20000); break; // Ajusta trans. 2
    case 8:                                                                     // Velocidade mínima
      velocidadeMin = constrain(velocidadeMin + delta * 5, 5, velocidadeMax - 5); // Altera em passos de 5%
      velocidadePct = constrain(velocidadePct, velocidadeMin, velocidadeMax);   // Reenquadra velocidade atual
      break;                                                                    // Fim case 8
    case 9:                                                                     // Velocidade máxima
      velocidadeMax = constrain(velocidadeMax + delta * 5, velocidadeMin + 5, 100); // Altera em passos de 5%
      velocidadePct = constrain(velocidadePct, velocidadeMin, velocidadeMax);   // Reenquadra velocidade atual
      break;                                                                    // Fim case 9
    case 10:                                                                    // Velocidade da esteira
      velocidadePct = constrain(velocidadePct + delta * 5, velocidadeMin, velocidadeMax); // Passos de 5%
      publicarStatusMQTT();                                                     // Sincroniza no app
      break;                                                                    // Fim case 10
    case 11:                                                                    // Velocidade da ferramenta Y3
      velocidadeFerrPct = constrain(velocidadeFerrPct + delta * 5, 10, 100);    // Passos de 5% (10..100%)
      publicarStatusMQTT();                                                     // Sincroniza no app
      break;                                                                    // Fim case 11
    case 12:                                                                    // Meta de peças do lote
      aplicarNovaMeta((long)metaPecas + delta);                                 // Incrementa ou decrementa meta
      publicarStatusMQTT();                                                     // Sincroniza nova meta no app
      break;                                                                    // Fim case 12
    case 13:                                                                    // Resetar contagem do lote / palete
      contadorPecas = 0;                                                        // Zera peças do lote
      pecasNoPalete = 0;                                                        // Esvazia pilha visual do palete
      ledFimContagem = false;                                                   // Apaga LED de fim de lote
      pecaTemBarcode = false;                                                   // Limpa etiqueta pendente
      noTone(BUZZER_PIN);                                                       // Silencia buzzer
      digitalWrite(LED_FIM_CONT, LOW);                                          // Apaga LED físico externo
      if (estadoAtual == META_ATINGIDA) estadoAtual = PARADA;                   // Libera máquina para novo lote
      prevPecas = 99999; prevPalete = -1; prevLedFim = -1; prevEstado = -1;     // Força redesenho no TFT
      publicarStatusMQTT();                                                     // Sincroniza com o app
      break;                                                                    // Fim case 13
    case 14:                                                                    // Zerar totalizador geral
      totalPecas = 0;                                                           // Só aqui o totalizador é zerado
      prevTotal = 99999;                                                        // Força redesenho no TFT
      publicarStatusMQTT();                                                     // Sincroniza no app web
      break;                                                                    // Fim case 14
    case 15:                                                                    // Seleção da ferramenta Y3
      ferramentaAtual = (ferramentaAtual + delta + 3) % 3;                      // Alterna: Furadeira / Lixadeira / Pulsador
      faseFerramenta = 0;                                                       // Reinicia fase da animação
      prevFerramenta = -1;                                                      // Força atualização do ícone no sinóptico
      prevY3 = -1;                                                              // Força redesenho do cabeçote Y3
      prevFaseFerramenta = -1;                                                  // Força redesenho da fase da ferramenta
      publicarStatusMQTT();                                                     // Notifica app
      break;                                                                    // Fim case 15
    case 16:                                                                    // Sair da tela de configuração
      modoConfig = false;                                                       // Retorna para tela operação
      tft.fillScreen(COR_FUNDO);                                                // Limpa tela
      desenharInterfaceFixa();                                                  // Redesenha interface fixa
      invalidarCacheDisplay();                                                  // Força redesenho de todos itens
      publicarStatusMQTT();                                                     // Garante sincronismo final com o app
      return;                                                                   // Sai imediatamente
  }                                                                             // Fim do switch itemConfig
  cfgPrecisaRedesenhar = true;                                                  // Atualiza menu config na tela
}                                                                               // Fim de ajustarValorConfig

void lerBotoes() {                                                              // Lê pinos digitais com debounce
  unsigned long agora = millis();                                               // Tempo atual
  bool bDes = (digitalRead(BTN_DESLIGA) == LOW);                                // True se pino 38 pressionado
  bool bHor = (digitalRead(BTN_HORARIO) == LOW);                                // True se pino 39 pressionado
  bool bAnt = (digitalRead(BTN_ANTIHOR) == LOW);                                // True se pino 40 pressionado

  if (!modoConfig && bHor && bAnt) {                                            // Combo 39 + 40 para abrir config
    if (!comboAtivo) {                                                          // Início do pressionamento
      comboAtivo = true;                                                        // Liga flag do combo
      tComboCfg = agora;                                                        // Marca tempo inicial
    } else if (agora - tComboCfg >= 3000) {                                     // Segurou por 3 segundos
      comboAtivo = false;                                                       // Reseta combo
      modoConfig = true;                                                        // Entra na tela de configuração
      sistemaAtivo = false;                                                     // Para operação automática
      noTone(BUZZER_PIN);                                                       // Silencia buzzer se ativo
      controlarInversor(false, true, 0);                                        // Para esteira
      desligarAtuadores();                                                      // Desliga atuadores
      itemConfig = 0;                                                           // Começa no primeiro item
      cfgPrecisaRedesenhar = true;                                              // Desenha menu config
      tDebounce[0] = tDebounce[1] = tDebounce[2] = agora + 400;                 // Evita clique acidental
    }                                                                           // Fim do teste 3s
    return;                                                                     // Sai durante o combo
  } else {                                                                      // Se soltou algum botão
    comboAtivo = false;                                                         // Cancela combo
  }                                                                             // Fim da detecção de combo

  if (modoConfig) {                                                             // Navegação dentro da config
    if (bDes && (agora - tDebounce[0] > 220)) {                                 // Botão 38: próximo item
      tDebounce[0] = agora;                                                     // Atualiza debounce
      itemConfig = (itemConfig + 1) % 17;                                       // Percorre itens 0..16
      cfgPrecisaRedesenhar = true;                                              // Redesenha seleção
    }                                                                           // Fim botão 38 config
    if (bHor && (agora - tDebounce[1] > 170)) {                                 // Botão 39: aumenta / executa
      tDebounce[1] = agora;                                                     // Atualiza debounce
      ajustarValorConfig(+1);                                                   // Incrementa parâmetro
    }                                                                           // Fim botão 39 config
    if (bAnt && (agora - tDebounce[2] > 170)) {                                 // Botão 40: diminui / executa
      tDebounce[2] = agora;                                                     // Atualiza debounce
      ajustarValorConfig(-1);                                                   // Decrementa parâmetro
    }                                                                           // Fim botão 40 config
    return;                                                                     // Não executa comandos normais
  }                                                                             // Fim do bloco modoConfig

  if (bDes && (agora - tDebounce[0] > 250)) {                                   // Botão 38: DESLIGA
    tDebounce[0] = agora;                                                       // Atualiza debounce
    tPulsoDesliga = agora + 1000;                                               // Pisca botão vermelho por 1s
    sistemaAtivo = false;                                                       // Desativa máquina
    ledFimContagem = false;                                                     // Limpa LED fim
    noTone(BUZZER_PIN);                                                         // Desliga buzzer
    estadoAtual = PARADA;                                                       // Vai para PARADA
    publicarStatusMQTT();                                                       // Notifica app
  }                                                                             // Fim botão 38
  if (bHor && (agora - tDebounce[1] > 250)) {                                   // Botão 39: HORÁRIO (intertravado)
    tDebounce[1] = agora;                                                       // Atualiza debounce
    tPulsoHorario = agora + 1000;                                               // Pisca botão verde por 1s
    if (!(esteiraGirando && !sentidoHorario) && estadoAtual != MANUAL_ANTIHORARIO) {
      ledFimContagem = false;                                                   // Limpa LED fim
      noTone(BUZZER_PIN);                                                       // Desliga buzzer
      digitalWrite(LED_FIM_CONT, LOW);                                          // Apaga LED externo
      sentidoHorario = true;                                                    // Seleciona sentido horário
      sistemaAtivo = true;                                                      // Liga ciclo automático
      estadoAtual = PARADA;                                                     // Dispara partida no próximo ciclo
      publicarStatusMQTT();                                                     // Notifica app
    }                                                                           // Fim intertravamento
  }                                                                             // Fim botão 39
  if (bAnt && (agora - tDebounce[2] > 250)) {                                   // Botão 40: LIGA AH (intertravado)
    tDebounce[2] = agora;                                                       // Atualiza debounce
    tPulsoAntiHor = agora + 1000;                                               // Pisca botão azul por 1s
    if (!esteiraGirando && estadoAtual == PARADA) {                             // Só permite partir em reverso se parada
      desligarAtuadores();                                                      // Desliga atuadores
      ledFimContagem = false;                                                   // Limpa LED fim
      noTone(BUZZER_PIN);                                                       // Desliga buzzer
      sentidoHorario = false;                                                   // Seleciona sentido reverso
      sistemaAtivo = true;                                                      // Liga esteira
      estadoAtual = MANUAL_ANTIHORARIO;                                         // Entra em modo reverso
      publicarStatusMQTT();                                                     // Notifica app
    }                                                                           // Fim intertravamento
  }                                                                             // Fim botão 40
  bool bRst = (digitalRead(BTN_RESET) == LOW);                                  // True se botão amarelo RESET pressionado
  if (bRst && (agora - tDebounce[3] > 250)) {                                   // Botão RESET: zera lote e alerta
    tDebounce[3] = agora;                                                       // Atualiza debounce
    contadorPecas = 0; pecasNoPalete = 0;                                       // Zera contagem do lote e palete
    ledFimContagem = false;                                                     // Apaga LED fim
    pecaTemBarcode = false;                                                     // Limpa etiqueta
    noTone(BUZZER_PIN);                                                         // Silencia buzzer
    digitalWrite(LED_FIM_CONT, LOW);                                            // Apaga LED externo
    if (estadoAtual == META_ATINGIDA) estadoAtual = PARADA;                     // Libera máquina para novo lote
    tPulsoReset = millis() + 1000;                                              // Pisca botão amarelo por 1s
    publicarStatusMQTT();                                                       // Notifica app
  }                                                                             // Fim botão RESET
}                                                                               // Fim de lerBotoes

// =============================================================================
// WI-FI E MQTT (100% COMPATÍVEL COM CHEsteira_Desktop-v23)                     // Comunicação remota
// =============================================================================
void gerenciarWiFi() {                                                          // Verifica conexão Wi-Fi
  if (WiFi.status() == WL_CONNECTED) {                                          // Se conectado
    digitalWrite(LED_BUILTIN, HIGH);                                            // LED interno aceso fixo
  } else {                                                                      // Se desconectado
    if (millis() - tLedBlink >= 250) {                                          // Pisca LED interno a cada 250ms
      tLedBlink = millis();                                                     // Atualiza marco
      digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));                     // Alterna LED interno
    }                                                                           // Fim do pisca
    if (millis() - tWifiCheck >= 10000) {                                       // Tenta reconectar a cada 10s
      tWifiCheck = millis();                                                    // Atualiza marco
      WiFi.disconnect();                                                        // Limpa sessão antiga
      WiFi.begin(WIFI_SSID, WIFI_PASS);                                         // Reconecta ao roteador
    }                                                                           // Fim da reconexão
  }                                                                             // Fim do if Wi-Fi
}                                                                               // Fim de gerenciarWiFi

void gerenciarMQTT() {                                                          // Verifica conexão MQTT
  if (WiFi.status() != WL_CONNECTED) return;                                    // Exige Wi-Fi ativo
  if (!mqtt.connected()) {                                                      // Se caiu conexão MQTT
    if (millis() - tMqttCheck >= 5000) {                                        // Tenta reconectar a cada 5s
      tMqttCheck = millis();                                                    // Atualiza marco
      String clientId = "CHEsteiraV23-" + String(random(0xffff), HEX);          // Gera ID aleatório único
      if (mqtt.connect(clientId.c_str())) {                                     // Tenta conectar ao broker
        mqtt.subscribe(TOPIC_CMD);                                              // Assina tópico de comandos
        publicarStatusMQTT();                                                   // Envia estado inicial
      }                                                                         // Fim do connect
    }                                                                           // Fim do intervalo 5s
  } else {                                                                      // Se conectado
    mqtt.loop();                                                                // Mantém keep-alive e callbacks
  }                                                                             // Fim do if mqtt.connected
}                                                                               // Fim de gerenciarMQTT

void callbackMQTT(char* topic, byte* payload, unsigned int length) {            // Recebe comandos do painel desktop
  String msg = "";                                                              // String para montar mensagem
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];            // Converte bytes em String
  msg.trim();                                                                   // Remove espaços extras
  Serial.println("MQTT CMD: " + msg);                                           // Log serial para depuração

  if (msg == "STOP") {                                                          // Comando parar
    tPulsoDesliga = millis() + 1000;                                            // Pisca botão vermelho por 1s
    sistemaAtivo = false;                                                       // Desativa ciclo
    ledFimContagem = false;                                                     // Apaga LED fim
    noTone(BUZZER_PIN);                                                         // Desliga buzzer
    estadoAtual = PARADA;                                                       // Vai para PARADA
  } else if (msg == "START" || msg == "DIR_HOR") {                              // Comando ligar horário (intertravado)
    tPulsoHorario = millis() + 1000;                                            // Pisca botão verde por 1s
    if (!(esteiraGirando && !sentidoHorario) && estadoAtual != MANUAL_ANTIHORARIO) {
      ledFimContagem = false;                                                   // Apaga LED fim
      noTone(BUZZER_PIN);                                                       // Desliga buzzer
      digitalWrite(LED_FIM_CONT, LOW);                                          // Garante LED externo apagado
      sentidoHorario = true; sistemaAtivo = true; estadoAtual = PARADA;         // Inicia ciclo automático
    }
  } else if (msg == "DIR_ANTI") {                                               // Comando modo reverso (intertravado)
    tPulsoAntiHor = millis() + 1000;                                            // Pisca botão azul por 1s
    if (!esteiraGirando && estadoAtual == PARADA) {
      desligarAtuadores();                                                      // Recua cilindros
      ledFimContagem = false;                                                   // Apaga LED fim
      noTone(BUZZER_PIN);                                                       // Desliga buzzer
      sentidoHorario = false; sistemaAtivo = true; estadoAtual = MANUAL_ANTIHORARIO; // Entra em reverso
    }
  } else if (msg == "SIM_SS1") {                                                // Pulso remoto SS1
    simSS1 = true;                                                              // Seta flag consumida na máquina
    tPulsoSS1 = millis() + 450;                                                 // Mantém visual aceso por 450ms
  } else if (msg == "SIM_SS2_BC") {                                             // Pulso remoto SS2 (impressora BC)
    simSS2 = true;                                                              // Seta flag consumida na máquina
    tPulsoSS2 = millis() + 450;                                                 // Mantém visual aceso por 450ms
  } else if (msg == "SIM_SS2" || msg == "SIM_SS3") {                            // Pulso remoto SS3 (Desktop-v23 envia SIM_SS2)
    simSS3 = true;                                                              // Seta flag consumida na máquina
    tPulsoSS3 = millis() + 450;                                                 // Mantém visual aceso por 450ms
  } else if (msg == "RESET_CONT" || msg == "ESVAZIAR_PALETE") {                 // Zera lote e esvazia palete
    contadorPecas = 0; pecasNoPalete = 0;                                       // NÃO zera totalPecas
    ledFimContagem = false;                                                     // Apaga LED fim
    pecaTemBarcode = false;                                                     // Limpa etiqueta
    noTone(BUZZER_PIN);                                                         // Desliga buzzer
    digitalWrite(LED_FIM_CONT, LOW);                                            // Apaga LED físico
    if (estadoAtual == META_ATINGIDA) estadoAtual = PARADA;                     // Libera para novo lote
    tPulsoReset = millis() + 1000;                                              // Pisca botão amarelo por 1s
  } else if (msg == "RESET_TOTAL") {                                            // Comando exclusivo da config web
    totalPecas = 0;                                                             // Zera totalizador geral
    prevTotal = 99999;                                                          // Força redesenho no TFT
  } else if (msg.startsWith("VEL:")) {                                          // Ajuste de velocidade da esteira
    velocidadePct = constrain(msg.substring(4).toInt(), velocidadeMin, velocidadeMax); // Limita entre mín e máx
  } else if (msg.startsWith("VELFERR:")) {                                      // Ajuste de velocidade da ferramenta Y3
    velocidadeFerrPct = constrain(msg.substring(8).toInt(), 10, 100);           // Limita entre 10% e 100%
  } else if (msg.startsWith("VFERR:")) {                                        // Compatibilidade com comando VFERR: (v25/app)
    velocidadeFerrPct = constrain(msg.substring(6).toInt(), 10, 100);           // Limita entre 10% e 100%
  } else if (msg.startsWith("VMIN:")) {                                         // Ajuste de vel. mínima
    velocidadeMin = constrain(msg.substring(5).toInt(), 5, velocidadeMax - 5);  // Atualiza mínimo
    velocidadePct = constrain(velocidadePct, velocidadeMin, velocidadeMax);     // Reenquadra vel. atual
  } else if (msg.startsWith("VMAX:")) {                                         // Ajuste de vel. máxima
    velocidadeMax = constrain(msg.substring(5).toInt(), velocidadeMin + 5, 100);// Atualiza máximo
    velocidadePct = constrain(velocidadePct, velocidadeMin, velocidadeMax);     // Reenquadra vel. atual
  } else if (msg.startsWith("META:")) {                                         // Ajuste de meta do lote
    aplicarNovaMeta(msg.substring(5).toInt());                                  // Aplica nova meta
  } else if (msg.startsWith("TS1:")) {                                          // Delay pós-SS1 (ms)
    tempoDelaySS1 = constrain(msg.substring(4).toInt(), 100, 15000);            // Limita entre 0,1s e 15s
  } else if (msg.startsWith("TY1:")) {                                          // Tempo Y1 (ms)
    tempoY1 = constrain(msg.substring(4).toInt(), 200, 15000);                  // Limita entre 0,2s e 15s
  } else if (msg.startsWith("TY2:")) {                                          // Tempo Y2 (ms)
    tempoY2 = constrain(msg.substring(4).toInt(), 200, 15000);                  // Limita entre 0,2s e 15s
  } else if (msg.startsWith("TY3:")) {                                          // Tempo Y3 (ms)
    tempoY3 = constrain(msg.substring(4).toInt(), 200, 15000);                  // Limita entre 0,2s e 15s
  } else if (msg.startsWith("TRY3:")) {                                         // Tempo recuo Y3 (ms)
    tempoRecuoY3 = constrain(msg.substring(5).toInt(), 200, 15000);             // Limita entre 0,2s e 15s
  } else if (msg.startsWith("TBC:")) {                                          // Tempo impressora BC (ms)
    tempoBarcode = constrain(msg.substring(4).toInt(), 200, 15000);             // Limita entre 0,2s e 15s
  } else if (msg.startsWith("TMUN:")) {                                         // Transição Y1->SS1 (ms)
    tempoTransMun = constrain(msg.substring(5).toInt(), 500, 20000);            // Limita entre 0,5s e 20s
  } else if (msg.startsWith("TPAL:")) {                                         // Transição Y3->SS3 (ms)
    tempoTransPal = constrain(msg.substring(5).toInt(), 500, 20000);            // Limita entre 0,5s e 20s
  } else if (msg.startsWith("FERR:")) {                                         // Seleção remota da ferramenta Y3 (índice 0..2 ou nome)
    String valFerr = msg.substring(5);
    valFerr.trim();
    valFerr.toUpperCase();
    if (valFerr.indexOf("FUR") >= 0) ferramentaAtual = FERR_FURADEIRA;
    else if (valFerr.indexOf("LIX") >= 0) ferramentaAtual = FERR_LIXADEIRA;
    else if (valFerr.indexOf("PUL") >= 0) ferramentaAtual = FERR_PULSADOR;
    else ferramentaAtual = constrain(valFerr.toInt(), 0, 2);                    // 0=Furadeira, 1=Lixadeira, 2=Pulsador
    faseFerramenta = 0;                                                         // Reinicia fase da animação
    prevFerramenta = -1; prevY3 = -1; prevFaseFerramenta = -1;                  // Atualiza sinóptico e cabeçote imediatamente
  }                                                                             // Fim do parser de comandos
  if (modoConfig) cfgPrecisaRedesenhar = true;                                  // Atualiza menu config local
  publicarStatusMQTT();                                                         // Responde imediatamente ao app
}                                                                               // Fim de callbackMQTT

void publicarStatusMQTT() {                                                     // Monta e envia JSON Desktop-v23
  if (!mqtt.connected()) return;                                                // Sai se offline
  bool s1 = (digitalRead(SENSOR_SS1) == LOW) || (millis() < tPulsoSS1);         // Estado combinado SS1
  bool s2 = (digitalRead(SENSOR_SS2) == LOW) || (millis() < tPulsoSS2);         // Estado combinado SS2 (impressora)
  bool s3 = (digitalRead(SENSOR_SS3) == LOW) || (millis() < tPulsoSS3);         // Estado combinado SS3 (saída)
  bool operando = esteiraGirando || digitalRead(ATUADOR_Y1) || digitalRead(ATUADOR_Y2) || digitalRead(ATUADOR_Y3) || impressoraAtiva;

  String json = "{";                                                            // Abre objeto JSON
  json += "\"ativo\":" + String(sistemaAtivo ? "true" : "false") + ",";         // Campo ativo
  json += "\"girando\":" + String(esteiraGirando ? "true" : "false") + ",";     // Campo girando
  json += "\"operando\":" + String(operando ? "true" : "false") + ",";          // Campo atenção (esteira/atuador)
  json += "\"ledFim\":" + String(ledFimContagem ? "true" : "false") + ",";      // Campo LED fim
  json += "\"alertaPalete\":" + String(estadoAtual == META_ATINGIDA ? "true" : "false") + ","; // Campo alerta palete
  json += "\"estado\":\"" + nomeEstado(estadoAtual) + "\",";                    // Texto do estado atual
  json += "\"sentido\":\"" + String(sentidoHorario ? "HOR" : "ANTI") + "\",";   // Sentido de giro ("HOR"/"ANTI")
  json += "\"vel\":" + String(velocidadePct) + ",";                             // Velocidade atual
  json += "\"vmin\":" + String(velocidadeMin) + ",";                            // Velocidade mínima
  json += "\"vmax\":" + String(velocidadeMax) + ",";                            // Velocidade máxima
  json += "\"pecas\":" + String(contadorPecas) + ",";                           // Contador do lote
  json += "\"total\":" + String(totalPecas) + ",";                              // Totalizador geral
  json += "\"meta\":" + String(metaPecas) + ",";                                // Meta do lote
  json += "\"palete\":" + String(pecasNoPalete) + ",";                          // Caixas no palete
  json += "\"pecaX\":" + String(posPecaX) + ",";                                // Posição X da peça
  json += "\"pecaY\":" + String(posPecaY) + ",";                                // Posição Y da peça
  json += "\"y1\":" + String(digitalRead(ATUADOR_Y1)) + ",";                    // Estado Y1
  json += "\"y2\":" + String(digitalRead(ATUADOR_Y2)) + ",";                    // Estado Y2
  json += "\"y3\":" + String(digitalRead(ATUADOR_Y3)) + ",";                    // Estado Y3
  json += "\"ss1\":" + String(s1 ? 1 : 0) + ",";                                // Estado SS1
  json += "\"ss2\":" + String(s3 ? 1 : 0) + ",";                                // Compatível Desktop-v23: saída = SS3
  json += "\"ss2bc\":" + String(s2 ? 1 : 0) + ",";                              // Novo sensor da impressora BC
  json += "\"ss3\":" + String(s3 ? 1 : 0) + ",";                                // Sensor fim da esteira (SS3)
  json += "\"bc\":" + String(impressoraAtiva ? 1 : 0) + ",";                    // Estado da impressora BC
  json += "\"ts1\":" + String(tempoDelaySS1) + ",";                             // Tempo pós-SS1
  json += "\"ty1\":" + String(tempoY1) + ",";                                   // Tempo Y1
  json += "\"ty2\":" + String(tempoY2) + ",";                                   // Tempo Y2
  json += "\"ty3\":" + String(tempoY3) + ",";                                   // Tempo Y3
  json += "\"try3\":" + String(tempoRecuoY3) + ",";                             // Tempo recuo Y3
  json += "\"tbc\":" + String(tempoBarcode) + ",";                              // Tempo impressora BC
  json += "\"tmun\":" + String(tempoTransMun) + ",";                            // Tempo trans. 1
  json += "\"tpal\":" + String(tempoTransPal) + ",";                            // Tempo trans. 2
  json += "\"ferr\":" + String(ferramentaAtual) + ",";                          // Ferramenta Y3 (0..2)
  json += "\"vferr\":" + String(velocidadeFerrPct);                               // Velocidade da ferramenta Y3 (10..100%)
  json += "}";                                                                  // Fecha objeto JSON
  mqtt.publish(TOPIC_STATUS, json.c_str());                                     // Publica no broker
}                                                                               // Fim de publicarStatusMQTT

// =============================================================================
// DESENHO: CILINDROS, SENSORES, IMPRESSORA, MOTOR, PALETE E CORREIA            // Rotinas gráficas do TFT
// =============================================================================
void desenharCilindroH(int x, int y, int w, int h, bool ativo) {                // Desenha camisa horizontal
  uint16_t corCamisa = ativo ? COR_VERDE : COR_PRATA;                           // Verde ativo / prata repouso
  tft.fillRect(x, y, 3, h, COR_CINZA_ESC);                                      // Cabeçote esquerdo
  tft.fillRect(x + w - 3, y, 3, h, COR_CINZA_ESC);                              // Cabeçote direito
  tft.fillRect(x + 3, y + 1, w - 6, h - 2, corCamisa);                          // Corpo do cilindro
  tft.drawFastHLine(x + 3, y + 3, w - 6, COR_BRANCO);                           // Reflexo superior
  tft.drawRect(x, y, w, h, COR_BRANCO);                                         // Contorno externo
  tft.fillRect(x + 4, y - 3, 3, 3, COR_AZUL_AR);                                // Conexão ar traseira
  tft.fillRect(x + w - 7, y - 3, 3, 3, COR_AZUL_AR);                            // Conexão ar dianteira
}                                                                               // Fim de desenharCilindroH

void desenharCilindroV(int x, int y, int w, int h, bool ativo) {                // Desenha camisa vertical
  uint16_t corCamisa = ativo ? COR_VERMELHO : COR_PRATA;                        // Vermelho ativo / prata repouso
  tft.fillRect(x, y, w, 3, COR_CINZA_ESC);                                      // Cabeçote superior
  tft.fillRect(x, y + h - 3, w, 3, COR_CINZA_ESC);                              // Cabeçote inferior
  tft.fillRect(x + 1, y + 3, w - 2, h - 6, corCamisa);                          // Corpo do cilindro
  tft.drawFastVLine(x + 4, y + 3, h - 6, COR_BRANCO);                           // Reflexo lateral
  tft.drawRect(x, y, w, h, COR_BRANCO);                                         // Contorno externo
  tft.fillRect(x + w, y + 4, 3, 3, COR_AZUL_AR);                                // Conexão ar superior
  tft.fillRect(x + w, y + h - 7, 3, 3, COR_AZUL_AR);                            // Conexão ar inferior
}                                                                               // Fim de desenharCilindroV

void desenharMagazineY1() {                                                       // Magazine de peças alinhado em y=52
  // Paredes internas em x=31..52 (22px). Caixa 18px centrada em x=33 (folga de 2px cada lado).
  tft.drawFastVLine(30, 52, 86, COR_PRATA);                                     // Parede esquerda (topo y=52)
  tft.drawFastVLine(53, 52, 86, COR_PRATA);                                     // Parede direita (topo y=52)
  tft.drawFastHLine(28, 52, 28, COR_CINZA);                                     // Topo do magazine em y=52
  desenharCaixa(33, 114, 18, 22, false);                                        // Peça 1 aguardando Y1
  desenharCaixa(33,  90, 18, 22, false);                                        // Peça 2
  desenharCaixa(33,  66, 18, 22, false);                                        // Peça 3
  tft.setTextColor(COR_TITULO, COR_FUNDO);                                      // Cor do rótulo
  tft.setCursor(33, 38); tft.print("MAG");                                      // Rótulo MAG acima da linha y=52
}                                                                               // Fim de desenharMagazineY1

void desenharSuporteSensor(int sx) {                                            // Suporte vertical individual sob a esteira
  tft.fillRect(sx - 9, 174, 4, 2, COR_CINZA);                                   // Aba esquerda fixada na base da esteira
  tft.fillRect(sx + 5, 174, 4, 2, COR_CINZA);                                   // Aba direita fixada na base da esteira
  tft.fillRect(sx - 8, 175, 2, 15, COR_CINZA_ESC);                              // Haste vertical esquerda
  tft.fillRect(sx + 6, 175, 2, 15, COR_CINZA_ESC);                              // Haste vertical direita
}                                                                               // Fim de desenharSuporteSensor

void desenharSuportesDiscretos() {                                              // Suportes verticais fixados na esteira
  // Suportes verticais individuais fixando SS1, SS2 e SS3 diretamente sob a esteira (y=174..190)
  const int posSens[3] = { POS_SS1_X, POS_SS2_X, POS_SS3_X };
  for (int i = 0; i < 3; i++) {
    desenharSuporteSensor(posSens[i]);                                          // Desenha suporte do sensor i
  }
  // Suportes discretos de Y1 e Y2
  tft.fillRect(6, 140, 2, 14, COR_CINZA);                                       // Base traseira Y1
  tft.drawFastVLine(18, 152, 54, COR_CINZA_ESC);                                // Coluna de apoio Y1
  tft.fillRect(CELULA1_X - 44, 141, 2, 13, COR_CINZA);                          // Base Y2 esquerda
  tft.fillRect(CELULA1_X + 42, 141, 2, 13, COR_CINZA);                          // Base Y2 direita
  tft.drawFastVLine(CELULA1_X - 32, 152, 10, COR_CINZA_ESC);                    // Apoio Y2 esquerda
  tft.drawFastVLine(CELULA1_X + 32, 152, 10, COR_CINZA_ESC);                    // Apoio Y2 direita
  // Pórtico discreto de fixação do atuador Y3 alinhado em y=52
  tft.drawFastVLine(CELULA1_X - 20, 52, 10, COR_CINZA_ESC);
  tft.drawFastVLine(CELULA1_X + 20, 52, 10, COR_CINZA_ESC);
  tft.drawFastHLine(CELULA1_X - 20, 52, 41, COR_CINZA);
}                                                                               // Fim de desenharSuportesDiscretos

void desenharBargrafVertical(int x, int y, int w, int h, int pct, uint16_t cor, const char* lbl) {
  tft.fillRect(x, y, w, h, COR_FUNDO);                                          // Limpa barra
  tft.drawRect(x, y, w, h, COR_PRATA);                                          // Moldura metálica
  int altPreench = (constrain(pct, 0, 100) * (h - 2)) / 100;                    // Altura proporcional
  if (altPreench > 0) {                                                         // Desenha barra preenchida
    tft.fillRect(x + 1, y + h - 1 - altPreench, w - 2, altPreench, cor);
  }
  tft.fillRect(x + w + 3, y, 30, h, COR_FUNDO);                                 // Limpa texto anterior
  tft.setTextColor(COR_BRANCO, COR_FUNDO);
  tft.setCursor(x + w + 3, y + 2);  tft.print(lbl);                             // Rótulo EST / FRR
  tft.setCursor(x + w + 3, y + 14); tft.print(String(pct) + "%");               // Percentual
}                                                                               // Fim de desenharBargrafVertical

void desenharY1(int y1) {                                                       // Desenha municiador Y1 (espessura média)
  desenharCilindroH(8, 141, 22, 11, y1);                                        // Camisa do cilindro Y1 (11px)
  tft.fillRect(30, 141, 26, 11, COR_FUNDO);                                     // Limpa curso da haste
  int h = y1 ? 20 : 5;                                                          // Comprimento avançado/recuado
  tft.fillRect(30, 145, h, 3, COR_PRATA);                                       // Haste metálica (3px)
  tft.fillRect(30 + h, 142, 3, 9, y1 ? COR_VERDE : COR_CINZA_ESC);              // Sapata empurradora (9px)
  tft.setTextColor(y1 ? COR_VERDE : COR_BRANCO, COR_FUNDO);                     // Cor do texto Y1
  tft.setCursor(12, 126); tft.print("Y1");                                      // Rótulo acima de Y1
}                                                                               // Fim de desenharY1

void desenharY2(int y2) {                                                       // Desenha fixação dupla Y2 centrada em CELULA1_X
  int cx = CELULA1_X;                                                           // Centro comum (140)
  desenharCilindroH(cx - 42, 142, 20, 10, y2);                                  // Camisa esquerda Y2 (10px)
  desenharCilindroH(cx + 22, 142, 20, 10, y2);                                  // Camisa direita Y2 (10px)
  tft.fillRect(cx - 22, 142, 13, 10, COR_FUNDO);                                // Limpa curso esquerdo
  tft.fillRect(cx + 9,  142, 13, 10, COR_FUNDO);                                // Limpa curso direito
  int h = y2 ? 10 : 3;                                                          // Curso da haste
  tft.fillRect(cx - 22, 145, h, 3, COR_PRATA);                                  // Haste esquerda (3px)
  tft.fillRect(cx - 22 + h, 143, 3, 8, y2 ? COR_VERDE : COR_CINZA_ESC);         // Sapata esquerda (8px)
  tft.fillRect(cx + 22 - h, 145, h, 3, COR_PRATA);                              // Haste direita (3px)
  tft.fillRect(cx + 22 - h - 3, 143, 3, 8, y2 ? COR_VERDE : COR_CINZA_ESC);     // Sapata direita (8px)
  tft.setTextColor(y2 ? COR_VERDE : COR_BRANCO, COR_FUNDO);                     // Cor dos rótulos Y2
  tft.setCursor(cx - 38, 128); tft.print("Y2");                                 // Rótulo Y2 esquerdo
  tft.setCursor(cx + 26, 128); tft.print("Y2");                                 // Rótulo Y2 direito
}                                                                               // Fim de desenharY2

String nomeFerramenta(int ferr) {                                                // Nome curto da ferramenta
  if (ferr == FERR_FURADEIRA) return "FURADEIRA";
  if (ferr == FERR_LIXADEIRA) return "LIXADEIRA";
  return "PULSADOR";
}                                                                               // Fim de nomeFerramenta

void desenharSimboloFerramenta(int ferr) {                                      // Ícone no extremo direito superior do sinóptico
  int bx = 276, by = 52, bw = 36, bh = 28;                                      // Alinhado em y=52 com mag, Y3 e produção
  tft.fillRoundRect(bx, by, bw, bh, 3, COR_CARD);                               // Fundo escuro do indicador
  tft.drawRoundRect(bx, by, bw, bh, 3, COR_TITULO);                             // Borda ciano
  int cx = bx + bw / 2;                                                         // Centro X (295)
  if (ferr == FERR_FURADEIRA) {                                                 // Ícone de furadeira (broca cônica)
    tft.fillRect(cx - 5, by + 4, 10, 6, COR_PRATA);                             // Mandril
    tft.fillTriangle(cx - 3, by + 10, cx + 3, by + 10, cx, by + 18, COR_AMARELO); // Broca
    tft.drawFastHLine(cx - 2, by + 13, 4, COR_FUNDO);                           // Espiral
    tft.setTextColor(COR_VERDE, COR_CARD);
    tft.setCursor(bx + 8, by + 19); tft.print("FUR");
  } else if (ferr == FERR_LIXADEIRA) {                                          // Ícone de lixadeira (disco abrasivo)
    tft.fillRect(cx - 2, by + 4, 4, 7, COR_PRATA);                              // Eixo
    tft.fillRect(cx - 9, by + 11, 18, 5, COR_VERDE);                            // Prato/disco abrasivo
    tft.drawRect(cx - 9, by + 11, 18, 5, COR_BRANCO);                           // Borda
    tft.drawFastVLine(cx - 4, by + 12, 3, COR_FUNDO);                           // Ranhura 1
    tft.drawFastVLine(cx + 4, by + 12, 3, COR_FUNDO);                           // Ranhura 2
    tft.setTextColor(COR_AMARELO, COR_CARD);
    tft.setCursor(bx + 8, by + 19); tft.print("LIX");
  } else {                                                                      // Ícone de pulsador (êmbolo com setas)
    tft.fillRect(cx - 2, by + 4, 4, 6, COR_PRATA);                              // Haste
    tft.fillRect(cx - 7, by + 10, 14, 5, COR_VERMELHO);                         // Sapatilha/punção
    tft.drawFastVLine(cx - 11, by + 6, 8, COR_TITULO);                          // Indicação sobe/desce
    tft.drawFastVLine(cx + 11, by + 6, 8, COR_TITULO);                          // Indicação sobe/desce
    tft.setTextColor(COR_VERMELHO, COR_CARD);
    tft.setCursor(bx + 8, by + 19); tft.print("PLS");
  }
}                                                                               // Fim de desenharSimboloFerramenta

void desenharY3(int y3) {                                                       // Desenha Y3 com cilindro mais comprido
  int cx = CELULA1_X;                                                           // Centro comum (140)
  desenharCilindroV(cx - 10, 54, 20, 34, y3);                                   // Camisa vertical Y3 alongada (y=54..88)
  tft.fillRect(cx - 16, 88, 32, 48, COR_FUNDO);                                 // Limpa curso vertical

  int desce = y3 ? 30 : 8;                                                      // Posição base descida/recuada
  if (y3 && ferramentaAtual == FERR_PULSADOR) {                                 // Pulsador avança e recua ciclicamente
    desce = (faseFerramenta % 2 == 0) ? 36 : 20;                                // Alterna entre avançado e recuado
  }

  tft.fillRect(cx - 2, 88, 4, desce, COR_PRATA);                                // Haste metálica
  int hy = 88 + desce;                                                          // Base inferior da haste

  if (ferramentaAtual == FERR_FURADEIRA) {                                      // Ferramenta 1: FURADEIRA (gira)
    tft.fillRect(cx - 6, hy, 12, 6, COR_CINZA_ESC);                             // Mandril cilíndrico
    tft.drawRect(cx - 6, hy, 12, 6, COR_BRANCO);                                // Borda do mandril
    tft.fillTriangle(cx - 3, hy + 6, cx + 3, hy + 6, cx, hy + 16, COR_PRATA);   // Broca cônica
    if (y3) {                                                                   // Linhas helicoidais simulando giro
      int off = faseFerramenta % 4;                                             // Deslocamento vertical da espiral
      for (int fy = hy + 7 + off; fy < hy + 15; fy += 3) {
        tft.drawFastHLine(cx - 2, fy, 4, COR_AMARELO);                          // Espiral girando
      }
      tft.drawFastHLine(cx - 10, hy + 12, 4, COR_TITULO);                       // Indicação visual de giro esq
      tft.drawFastHLine(cx + 6,  hy + 12, 4, COR_TITULO);                       // Indicação visual de giro dir
    }
  } else if (ferramentaAtual == FERR_LIXADEIRA) {                               // Ferramenta 2: LIXADEIRA (gira)
    tft.fillRect(cx - 14, hy, 28, 7, y3 ? COR_VERDE : COR_VERDE_ESCURO);        // Disco/tambor abrasivo
    tft.drawRect(cx - 14, hy, 28, 7, COR_BRANCO);                               // Borda do disco
    int off = y3 ? (faseFerramenta % 4) * 3 : 0;                                // Desloca ranhuras para girar
    for (int fx = cx - 12 + (off % 6); fx <= cx + 12; fx += 6) {
      tft.drawFastVLine(fx, hy + 1, 5, y3 ? COR_AMARELO : COR_CINZA);           // Dentes/grãos girando
    }
  } else {                                                                      // Ferramenta 3: PULSADOR (avança/recua)
    tft.fillRect(cx - 11, hy, 22, 8, y3 ? COR_VERMELHO : COR_VERDE_ESCURO);     // Cabeçote pulsador
    tft.drawRect(cx - 11, hy, 22, 8, COR_BRANCO);                               // Borda metálica
    tft.fillRect(cx - 6, hy + 8, 12, 3, COR_AMARELO);                           // Sapata de impacto
  }

  tft.setTextColor(y3 ? COR_VERMELHO : COR_BRANCO, COR_FUNDO);                  // Cor do rótulo Y3
  tft.setCursor(cx - 28, 66); tft.print("Y3");                                  // Rótulo centralizado ao lado de Y3
}                                                                               // Fim de desenharY3

void desenharImpressoraBC(bool ativa) {                                          // Desenha impressora compacta em SS2
  tft.fillRect(POS_SS2_X - 16, 114, 32, 20, COR_FUNDO);                         // Limpa área do rótulo em 2 linhas
  tft.setTextSize(1);                                                           // Fonte compacta
  tft.setTextColor(ativa ? COR_VERDE : COR_TITULO, COR_FUNDO);                  // Destaque verde quando imprimindo
  tft.setCursor(POS_SS2_X - 12, 115);                                           // "Imp." (4x6=24px) centrado em SS2
  tft.print("Imp.");                                                            // Linha superior: Imp.
  tft.setCursor(POS_SS2_X - 15, 125);                                           // "Barra" (5x6=30px) abaixo de Imp.
  tft.print("Barra");                                                           // Linha inferior: Barra
  tft.fillRect(POS_SS2_X - 9, 144, 18, 12, COR_CARD);                           // Corpo compacto junto à esteira
  tft.drawRect(POS_SS2_X - 9, 144, 18, 12, COR_PRATA);                          // Borda metálica
  tft.fillCircle(POS_SS2_X + 5, 152, 2, ativa ? COR_VERDE : COR_CINZA_ESC);     // LED status impressão
  if (ativa) {                                                                  // Se imprimindo etiqueta
    tft.drawFastHLine(POS_SS2_X - 7, 142, 14, COR_VERDE);                       // Barra ativa verde
    tft.fillRect(POS_SS2_X - 5, 136, 10, 5, COR_BRANCO);                        // Etiqueta saindo
  } else {                                                                      // Se em repouso
    tft.fillRect(POS_SS2_X - 5, 136, 10, 7, COR_FUNDO);                         // Limpa área acima
  }
}                                                                               // Fim de desenharImpressoraBC

void desenharFeixeSensor(int cx, bool ativo) {                                  // Feixe subindo debaixo da esteira
  int yFim = (cx == POS_SS2_X) ? 143 : 157;                                     // No SS2 para antes do corpo da impressora
  int altura = yFim - 134;                                                      // Altura útil do feixe
  tft.drawFastVLine(cx - 1, 134, altura, COR_FUNDO);                            // Limpa coluna esquerda
  tft.drawFastVLine(cx,     134, altura, COR_FUNDO);                            // Limpa coluna central
  tft.drawFastVLine(cx + 1, 134, altura, COR_FUNDO);                            // Limpa coluna direita

  uint16_t corFeixe = ativo ? COR_VERMELHO : COR_VERDE_ESCURO;                  // Vermelho ativo / verde escuro em repouso
  for (int y = 135; y < yFim; y += 5) {                                         // Feixe tracejado sem apagar impressora
    tft.drawFastVLine(cx, y, 3, corFeixe);                                      // Traço central
    if (ativo) tft.drawFastVLine(cx + 1, y, 3, corFeixe);                       // Reforço quando ativo
  }                                                                             // Fim do loop tracejado
  if (cx == POS_SS2_X) desenharImpressoraBC(impressoraAtiva);                   // Mantém impressora BC sempre visível
}                                                                               // Fim de desenharFeixeSensor

void desenharSensorIndustrial(int cx, bool caboEsq, const char* lbl, bool at) { // Sensor posicionado EMBAIXO da esteira
  desenharFeixeSensor(cx, at);                                                  // Desenha feixe óptico apontado p/ cima

  tft.fillRect(cx - 3, 174, 6, 2, at ? COR_VERMELHO : COR_LENTE_OFF);           // Lente emissora voltada p/ cima

  tft.fillRect(cx - 4, 176, 8, 5, COR_PRATA);                                   // Rosca superior do sensor
  tft.drawFastHLine(cx - 4, 178, 8, COR_CINZA_ESC);                             // Filete de rosca 1
  tft.drawFastHLine(cx - 4, 180, 8, COR_CINZA_ESC);                             // Filete de rosca 2

  tft.fillRoundRect(cx - 6, 181, 12, 11, 2, COR_SENSOR_BG);                     // Corpo do sensor embaixo da correia
  tft.drawRoundRect(cx - 6, 181, 12, 11, 2, COR_PRATA);                         // Borda metálica

  tft.fillCircle(cx, 186, 2, at ? COR_VERMELHO : COR_CINZA_ESC);                // LED indicador de detecção
  tft.drawCircle(cx, 186, 2, COR_BRANCO);                                       // Borda branca do LED

  tft.fillRect(cx - 3, 192, 6, 3, COR_CINZA_ESC);                               // Porca prensa-cabo inferior
  tft.drawRect(cx - 3, 192, 6, 3, COR_CINZA);                                   // Borda prensa-cabo

  if (caboEsq) {                                                                // Cabo saindo à esquerda
    tft.drawFastVLine(cx, 195, 4, COR_CINZA);                                   // Trecho vertical
    tft.drawFastHLine(cx - 9, 199, 9, COR_CINZA);                               // Trecho horizontal
  } else {                                                                      // Cabo saindo à direita
    tft.drawFastVLine(cx, 195, 4, COR_CINZA);                                   // Trecho vertical
    tft.drawFastHLine(cx, 199, 9, COR_CINZA);                                   // Trecho horizontal
  }                                                                             // Fim do cabo

  tft.setTextColor(at ? COR_VERMELHO : COR_BRANCO, COR_FUNDO);                  // Destaca rótulo se ativo
  tft.setCursor(cx - 9, 197);                                                   // Rótulo abaixo do corpo do sensor
  tft.print(lbl);                                                               // Imprime SS1, SS2 ou SS3
}                                                                               // Fim de desenharSensorIndustrial

void desenharMotorRedutor(bool girando, bool horario, int fase) {               // Desenha motoredutor esquerdo
  uint16_t corCorpo = girando ? COR_MOTOR : COR_CINZA_ESC;                        // Azul escuro em movimento / cinza parada
  tft.fillRect(8, 178, 18, 20, corCorpo);                                       // Carcaça do motor
  tft.drawRect(8, 178, 18, 20, COR_BRANCO);                                     // Borda da carcaça
  for (int fy = 181; fy <= 194; fy += 3) {                                      // Aletas de refrigeração
    tft.drawFastHLine(10, fy, 14, COR_FUNDO);                                   // Desenha ranhura
  }                                                                             // Fim das aletas
  tft.fillRect(13, 174, 8, 4, COR_CINZA);                                       // Caixa de ligação
  tft.fillRect(10, 198, 14, 8, COR_CINZA);                                      // Pé de fixação
  tft.fillRect(8, 203, 18, 3, COR_CINZA);                                       // Base no chão

  tft.fillRect(26, 176, 16, 20, COR_PRATA);                                     // Caixa redutora
  tft.drawRect(26, 176, 16, 20, COR_BRANCO);                                    // Borda do redutor
  tft.drawLine(36, 176, 40, 166, COR_BRANCO);                                   // Correia de transmissão 1
  tft.drawLine(40, 176, 44, 166, COR_BRANCO);                                   // Correia de transmissão 2

  tft.fillCircle(34, 186, 6, COR_CINZA_ESC);                                    // Polia indicadora
  int dx = 0, dy = 0;                                                           // Componentes do raio
  if (fase == 0) { dx = 5; dy = 0; }                                            // Ângulo 0°
  else if (fase == 1) { dx = 3; dy = 4; }                                       // Ângulo ~45°
  else if (fase == 2) { dx = 0; dy = 5; }                                       // Ângulo 90°
  else { dx = -3; dy = 4; }                                                     // Ângulo ~135°
  tft.drawLine(34 - dx, 186 - dy, 34 + dx, 186 + dy, girando ? COR_VERDE : COR_CINZA); // Eixo girando
  tft.fillCircle(34, 186, 2, COR_BRANCO);                                       // Centro da polia
}                                                                               // Fim de desenharMotorRedutor

void desenharCorreiaAnimada(bool girando, int offset) {                         // Desenha correia e taliscas
  uint16_t corCorreia = girando ? COR_ESTEIRA_MOV : COR_CINZA_ESC;              // Nova cor em movimento / cinza parada
  uint16_t corTalisca = girando ? COR_BRANCO : COR_CINZA;                       // Taliscas brancas nítidas em movimento

  tft.fillRoundRect(34, 158, 224, 16, 8, corCorreia);                           // Corpo da correia
  for (int x = 44 + (offset % 16); x < 246; x += 16) {                          // Loop das taliscas
    tft.fillRect(x, 159, 4, 3, corTalisca);                                     // Talisca superior
    int xi = 290 - x;                                                           // Espelhamento inferior
    if (xi >= 44 && xi <= 244) tft.fillRect(xi, 170, 4, 3, corTalisca);         // Talisca inferior
  }                                                                             // Fim do loop

  tft.fillCircle(42, 166, 7, COR_PRATA);                                        // Rolo esquerdo
  tft.fillCircle(250, 166, 7, COR_PRATA);                                       // Rolo direito
  int dx = ((offset / 4) % 2 == 0) ? 5 : 0;                                     // Alternância X do raio
  int dy = ((offset / 4) % 2 == 0) ? 0 : 5;                                     // Alternância Y do raio
  tft.drawLine(42 - dx, 166 - dy, 42 + dx, 166 + dy, COR_FUNDO);                // Raio rolo esquerdo
  tft.drawLine(250 - dx, 166 - dy, 250 + dx, 166 + dy, COR_FUNDO);              // Raio rolo direito
  tft.fillCircle(42, 166, 2, COR_FUNDO);                                        // Eixo esquerdo
  tft.fillCircle(250, 166, 2, COR_FUNDO);                                       // Eixo direito
}                                                                               // Fim de desenharCorreiaAnimada

void desenharPalete() {                                                         // Desenha palete de madeira
  tft.fillRect(268, 190, 42, 5, COR_MARROM);                                    // Prancha superior
  tft.drawRect(268, 190, 42, 5, COR_MARROM_ESC);                                // Borda superior
  tft.fillRect(270, 195, 6, 8, COR_MARROM);                                     // Taco esquerdo
  tft.drawRect(270, 195, 6, 8, COR_MARROM_ESC);                                 // Borda taco esquerdo
  tft.fillRect(286, 195, 6, 8, COR_MARROM);                                     // Taco central
  tft.drawRect(286, 195, 6, 8, COR_MARROM_ESC);                                 // Borda taco central
  tft.fillRect(302, 195, 6, 8, COR_MARROM);                                     // Taco direito
  tft.drawRect(302, 195, 6, 8, COR_MARROM_ESC);                                 // Borda taco direito
  tft.fillRect(268, 203, 42, 3, COR_MARROM);                                    // Prancha inferior
  tft.drawRect(268, 203, 42, 3, COR_MARROM_ESC);                                // Borda inferior
}                                                                               // Fim de desenharPalete

void desenharInterfaceFixa() {                                                  // Elementos estáticos do TFT
  tft.fillRect(0, 0, 320, 20, COR_CARD);                                        // Barra superior
  tft.setTextColor(COR_TITULO, COR_CARD);                                       // Cor do título
  tft.setTextSize(1);                                                           // Tamanho da fonte
  const char* titulo = "CELULA DE MANUFATURA E PALETIZACAO";                    // Título superior (34 chars = 204px)
  int txTitulo = (320 - (int)strlen(titulo) * 6) / 2;                           // Centraliza no quadro (x=58)
  tft.setCursor(txTitulo, 6);                                                   // Posição centralizada do título
  tft.print(titulo);                                                            // Desenha título centrado

  tft.drawRoundRect(2, 24, 316, 186, 4, COR_CINZA);                             // Quadro do sinóptico ampliado (sem caixa de status)

  tft.drawFastHLine(8, 206, 304, COR_CINZA);                                    // Linha do chão

  tft.fillRect(56, 174, 8, 32, COR_CINZA);                                      // Coluna apoio esquerda
  tft.fillRect(52, 203, 16, 3, COR_CINZA);                                      // Pé esquerdo
  tft.fillRect(228, 174, 8, 32, COR_CINZA);                                     // Coluna apoio direita
  tft.fillRect(224, 203, 16, 3, COR_CINZA);                                     // Pé direito

  desenharSuportesDiscretos();                                                  // Suportes discretos de sensores e atuadores
  desenharMagazineY1();                                                         // Magazine de peças sobre Y1
  desenharMotorRedutor(false, true, 0);                                         // Motor inicial parado
  desenharY1(0);                                                                // Y1 inicial recuado
  desenharY2(0);                                                                // Y2 inicial recuado
  desenharY3(0);                                                                // Y3 inicial recuado
  desenharImpressoraBC(false);                                                  // Impressora inicial em repouso

  desenharSensorIndustrial(POS_SS1_X, true,  "SS1", false);                     // SS1 em x=96
  desenharSensorIndustrial(POS_SS2_X, false, "SS2", false);                     // SS2 (impressora BC) em x=206
  desenharImpressoraBC(false);                                                  // Garante impressora visível sobre SS2
  desenharSensorIndustrial(POS_SS3_X, false, "SS3", false);                     // SS3 (saída) em x=248

  desenharPalete();                                                             // Base do palete
  desenharTotalizador(totalPecas);                                              // Totalizador acima do triângulo

  desenharSimboloFerramenta(ferramentaAtual);                                   // Símbolo da ferramenta no canto sup. direito

  // Barra inferior organizada (320px): 4 botões circulares | bargraf EST | bargraf FRR (sem +/-)
  tft.fillRect(0, 212, 320, 28, COR_FUNDO);                                     // Limpa faixa inferior
  desenharBotaoIndustrial(14,  213, 26, 26, COR_BTN_DES, COR_VERM_ESCURO, COR_BRANCO, "DES", false);
  desenharBotaoIndustrial(54,  213, 26, 26, COR_BTN_H,   COR_VERDE_ESCURO, COR_FUNDO,  "H",   false);
  desenharBotaoIndustrial(94,  213, 26, 26, COR_BTN_AH,  COR_AZUL_ESCURO, COR_BRANCO, "AH",  false);
  desenharBotaoIndustrial(134, 213, 26, 26, COR_BTN_RST, COR_AMAR_ESCURO, COR_FUNDO,  "RST", false);

  tft.drawFastVLine(176, 215, 22, COR_CINZA_ESC);                               // Separador comandos | EST

  // Bargraf vertical de velocidade da ESTEIRA (ajustável na tela Config ou no app)
  desenharBargrafVertical(188, 213, 12, 26, velocidadePct, COR_VERDE, "EST");

  tft.drawFastVLine(246, 215, 22, COR_CINZA_ESC);                               // Separador EST | FRR

  // Bargraf vertical de velocidade da FERRAMENTA (ajustável na tela Config ou no app)
  desenharBargrafVertical(258, 213, 12, 26, velocidadeFerrPct, COR_AMARELO, "FRR");
}                                                                               // Fim de desenharInterfaceFixa

void desenharBotaoIndustrial(int x, int y, int w, int h, uint16_t corBase, uint16_t corSombra, uint16_t corTexto, const char* lbl, bool piscarApagado) {
  int cx = x + w / 2;                                                           // Centro X do círculo
  int cy = y + h / 2;                                                           // Centro Y do círculo
  int r  = min(w, h) / 2 - 1;                                                   // Raio do botão circular
  // Botão NUNCA troca de cor: mantém corBase; ao acionar, apenas pisca alternando aro/brilho
  uint16_t corFundo = piscarApagado ? COR_FUNDO : corBase;                      // Pisca sem mudar a cor original do botão
  uint16_t corBorda = piscarApagado ? corBase : COR_BRANCO;                     // Aro mantém identidade da cor
  tft.fillCircle(cx, cy, r, corFundo);                                          // Corpo circular do botão
  tft.drawCircle(cx, cy, r, corBorda);                                          // Contorno circular
  int tw = (int)strlen(lbl) * 6;                                                // Largura do texto (fonte 1)
  tft.setTextSize(1);                                                           // Fonte compacta
  tft.setTextColor(piscarApagado ? corBase : corTexto, corFundo);               // Texto nítido nas duas fases do pisca
  tft.setCursor(cx - tw / 2, cy - 3);                                           // Centraliza inscrição no círculo
  tft.print(lbl);                                                               // Imprime inscrição
}                                                                               // Fim de desenharBotaoIndustrial

void desenharTelaConfig() {                                                     // Desenha menu local 0..16
  tft.fillScreen(COR_FUNDO);                                                    // Limpa tela
  tft.fillRect(0, 0, 320, 20, COR_CARD);                                        // Barra superior
  tft.setTextColor(COR_TITULO, COR_CARD);                                       // Cor do título
  tft.setTextSize(1);                                                           // Tamanho da fonte
  const char* tituloCfg = "CELULA MANUF. E PALETIZ. - CONFIG";                  // Título da tela config (33 chars = 198px)
  int txTituloCfg = (320 - (int)strlen(tituloCfg) * 6) / 2;                     // Centraliza no quadro (x=61)
  tft.setCursor(txTituloCfg, 6);                                                // Posição centralizada do título
  tft.print(tituloCfg);                                                         // Desenha título centrado

  String labels[17] = {                                                         // Lista de opções do menu
    "Tempo Y1 (Municiador):  " + String(tempoY1 / 1000.0, 1) + " s",            // Item 0: tempo Y1
    "Tempo Y2 (Fixacao):     " + String(tempoY2 / 1000.0, 1) + " s",            // Item 1: tempo Y2
    "Tempo Y3 (Ferr. 01):    " + String(tempoY3 / 1000.0, 1) + " s",            // Item 2: tempo Y3
    "Tempo Recuo Y3:         " + String(tempoRecuoY3 / 1000.0, 1) + " s",       // Item 3: tempo recuo Y3
    "Delay apos SS1:         " + String(tempoDelaySS1 / 1000.0, 1) + " s",      // Item 4: delay pós-SS1
    "Tempo Impressora BC:    " + String(tempoBarcode / 1000.0, 1) + " s",       // Item 5: impressora BC
    "Trans. Munic->Ferr 01:  " + String(tempoTransMun / 1000.0, 1) + " s",      // Item 6: transição 1
    "Trans. Ferr->Palete:    " + String(tempoTransPal / 1000.0, 1) + " s",      // Item 7: transição 2
    "Velocidade Minima:      " + String(velocidadeMin) + " %",                  // Item 8: vel. mínima
    "Velocidade Maxima:      " + String(velocidadeMax) + " %",                  // Item 9: vel. máxima
    "Velocidade Esteira:     " + String(velocidadePct) + " %",                  // Item 10: vel. esteira
    "Velocidade Ferramenta:  " + String(velocidadeFerrPct) + " %",              // Item 11: vel. ferramenta
    "Meta de Pecas:          " + String(metaPecas) + " un",                     // Item 12: meta do lote
    "Resetar Contagem (" + String(contadorPecas) + ")",                         // Item 13: resetar lote / palete
    "Zerar Totalizador (" + String(totalPecas) + ")",                           // Item 14: zerar totalizador
    "Ferramenta Y3:          " + nomeFerramenta(ferramentaAtual),               // Item 15: seleção de ferramenta
    "[ SALVAR E SAIR ]"                                                         // Item 16: sair
  };                                                                            // Fim da lista

  for (int i = 0; i < 17; i++) {                                                // Percorre todos os itens
    int y = 24 + i * 11;                                                        // Posição vertical compacta (17 itens: y=24..200)
    if (i == itemConfig) {                                                      // Item selecionado
      tft.fillRoundRect(10, y - 1, 300, 10, 2, COR_TITULO);                     // Destaque ciano
      tft.setTextColor(COR_FUNDO, COR_TITULO);                                  // Texto preto
    } else {                                                                    // Item não selecionado
      tft.setTextColor(COR_BRANCO, COR_FUNDO);                                  // Texto branco
    }                                                                           // Fim do destaque
    tft.setCursor(18, y);                                                       // Posição do texto
    tft.print(labels[i]);                                                       // Imprime rótulo e valor
  }                                                                             // Fim do loop do menu

  tft.fillRect(0, 218, 320, 22, COR_CARD);                                      // Barra inferior de ajuda
  tft.setTextColor(COR_AMARELO, COR_CARD);                                      // Texto amarelo
  tft.setCursor(10, 225);                                                       // Posição da legenda
  tft.print("38: PROXIMO   |   39: (+)   |   40: (-)");                         // Instrução dos botões
}                                                                               // Fim de desenharTelaConfig

void desenharCaixa(int x, int y, int w, int h, bool comBarcode) {               // Desenha caixa de papelão
  tft.fillRect(x, y, w, h, COR_CAIXA);                                          // Corpo da caixa
  tft.drawRect(x, y, w, h, COR_BORDA_CX);                                       // Borda marrom escura
  tft.drawFastHLine(x + 2, y + h / 2, w - 4, COR_FITA_CX);                      // Fita adesiva central
  if (comBarcode && w >= 12 && h >= 12) {                                       // Código de barras centralizado no meio da peça
    int bw = w - 6;                                                             // Largura da etiqueta
    int bh = 6;                                                                 // Altura da etiqueta
    int bx = x + (w - bw) / 2;                                                  // Centralizado horizontalmente
    int by = y + (h - bh) / 2;                                                  // Centralizado verticalmente
    tft.fillRect(bx, by, bw, bh, COR_BRANCO);                                   // Fundo branco da etiqueta
    tft.drawFastVLine(bx + 2, by + 1, bh - 2, COR_FUNDO);                       // Barra 1
    tft.drawFastVLine(bx + 5, by + 1, bh - 2, COR_FUNDO);                       // Barra 2
    tft.drawFastVLine(bx + 8, by + 1, bh - 2, COR_FUNDO);                       // Barra 3
    if (bw >= 12) tft.drawFastVLine(bx + 10, by + 1, bh - 2, COR_FUNDO);        // Barra 4 opcional
  }
}                                                                               // Fim de desenharCaixa

void desenharPilhaPalete(int qtd) {                                             // Desenha pilha 2 a 2 SOBRE o palete (y=190)
  tft.fillRect(266, 84, 46, 106, COR_FUNDO);                                    // Limpa y=84..189 (preserva prancha do palete y=190)
  int maxMostrar = min(qtd, 8);                                                 // 4 camadas x 2 colunas com tamanho real
  for (int i = 0; i < maxMostrar; i++) {                                        // Desenha caixa por caixa
    int col = i % 2;                                                            // Coluna 0 ou 1
    int row = i / 2;                                                            // Fileira vertical (0..3)
    int px = (col == 0) ? 269 : 289;                                            // 2 colunas com 18px cada + 2px folga
    int py = 166 - (row * 25);                                                  // row 0: y=166..189 | row 3: y=91..114
    desenharCaixa(px, py, 18, 24, true);                                        // Mesmo tamanho da peça na esteira
  }                                                                             // Fim do loop
}                                                                               // Fim de desenharPilhaPalete

void restaurarElementosSobrepostos(int rx, int ry, int rw, int rh) {            // Corrige áreas apagadas pela peça
  if (rx <= 56 && ry <= 140) desenharMagazineY1();                              // Restaura magazine sobre Y1
  if (rx < 60 && (ry + rh) >= 125) desenharY1(digitalRead(ATUADOR_Y1));         // Restaura Y1
  if (rx + rw >= CELULA1_X - 44 && rx <= CELULA1_X + 44 && (ry + rh) >= 127) desenharY2(digitalRead(ATUADOR_Y2)); // Restaura Y2
  if (rx + rw >= CELULA1_X - 18 && rx <= CELULA1_X + 18 && ry <= 145) desenharY3(digitalRead(ATUADOR_Y3)); // Restaura Y3
  if (rx + rw >= POS_SS2_X - 10 && rx <= POS_SS2_X + 10 && (ry + rh) >= 136) {  // Se peça cruzou impressora BC
    desenharImpressoraBC(impressoraAtiva);                                      // Restaura impressora
  }
  if (rx <= POS_SS1_X + 2 && rx + rw >= POS_SS1_X - 2 && ry + rh >= 134) {      // Se peça cruzou feixe SS1
    bool s1 = (digitalRead(SENSOR_SS1) == LOW) || (millis() < tPulsoSS1);       // Lê estado atual de SS1
    desenharFeixeSensor(POS_SS1_X, s1);                                         // Restaura feixe SS1
  }
  if (rx <= POS_SS2_X + 2 && rx + rw >= POS_SS2_X - 2 && ry + rh >= 134) {      // Se peça cruzou feixe SS2
    bool s2 = (digitalRead(SENSOR_SS2) == LOW) || (millis() < tPulsoSS2);       // Lê estado atual de SS2
    desenharFeixeSensor(POS_SS2_X, s2);                                         // Restaura feixe SS2
  }
  if (rx + rw >= 242 && rx <= 258 && ry + rh >= 158) {                          // Se peça cruzou o rolo direito / fim da correia
    desenharCorreiaAnimada(esteiraGirando, offsetCorreia);                      // Restaura correia e rolo direito
  }
  if (rx <= POS_SS3_X + 10 && rx + rw >= POS_SS3_X - 10 && ry + rh >= 134) {    // Se peça cruzou região de SS3
    bool s3 = (digitalRead(SENSOR_SS3) == LOW) || (millis() < tPulsoSS3);       // Lê estado atual de SS3
    if (ry + rh >= 170) {                                                       // Se desceu perto do suporte/corpo do sensor
      desenharSuporteSensor(POS_SS3_X);                                         // Restaura suporte individual de SS3
      desenharSensorIndustrial(POS_SS3_X, false, "SS3", s3);                    // Restaura corpo, lente, cabo e rótulo SS3
    } else {                                                                    // Se cruzou apenas o feixe óptico
      desenharFeixeSensor(POS_SS3_X, s3);                                       // Restaura feixe SS3
    }
  }
  if (rx + rw >= 266) {                                                         // Se peça entrou na área do palete
    desenharPilhaPalete(pecasNoPalete);                                         // Restaura pilha de caixas
    if (ry + rh >= 188) desenharPalete();                                       // Restaura base de madeira do palete
  }
  if (ry + rh >= 205) tft.drawFastHLine(8, 206, 304, COR_CINZA);                // Restaura linha do chão se tocada
}                                                                               // Fim de restaurarElementosSobrepostos

void atualizarDisplay() {                                                       // Atualização incremental anti-flicker
  tft.setTextSize(1);                                                           // Fonte padrão

  struct tm timeinfo;                                                           // Estrutura de hora local
  char horaStr[10] = "--:--:--";                                                // Texto padrão sem NTP
  if (getLocalTime(&timeinfo, 0)) strftime(horaStr, sizeof(horaStr), "%H:%M:%S", &timeinfo); // Formata HH:MM:SS
  if (String(horaStr) != prevHora) {                                            // Só redesenha quando muda o segundo
    prevHora = String(horaStr);                                                 // Salva novo cache
    tft.fillRect(252, 37, 50, 9, COR_FUNDO);                                    // Limpa área acima dos símbolos
    tft.setTextColor(COR_RELOGIO, COR_FUNDO);                                   // Cor azul sobre fundo preto
    tft.setCursor(253, 38);                                                     // Centrado sobre Operação (242) e Ferr. (276..311)
    tft.print(horaStr);                                                         // Exibe relógio fora da barra de título
  }                                                                             // Fim do relógio

  if ((int)estadoAtual != prevEstado) {                                         // Se mudou o estado
    prevEstado = (int)estadoAtual;                                              // Salva cache
    tft.fillRect(84, 34, 112, 14, COR_FUNDO);                                   // Limpa msg anterior sobre a ferramenta
    uint16_t corEstado = COR_FASE_PARADA;                                       // PARADA em prata
    if (estadoAtual == META_ATINGIDA) corEstado = COR_FASE_FIM;                 // FIM LOTE em vermelho vivo
    else if (sistemaAtivo) corEstado = COR_FASE_ATIVA;                          // Fase em ciclo em amarelo vivo
    String msgEst = nomeEstado(estadoAtual);                                    // Texto da etapa atual
    int tx = CELULA1_X - ((int)msgEst.length() * 6) / 2;                        // Centraliza sobre a ferramenta (x=140)
    tft.setTextColor(corEstado, COR_FUNDO);                                     // Aplica cor da etapa
    tft.setCursor(tx, 38);                                                      // Rente ao pórtico alinhado em y=52
    tft.print(msgEst);                                                          // Escreve nome da etapa
    if (estadoAtual != META_ATINGIDA) {                                         // Se saiu de fim de lote
      desenharLedAlertaPalete(false, false);                                    // Apaga LED/inscrição no palete
      prevPiscaAlerta = -1;                                                     // Reseta cache do pisca
    }
  }

  if (estadoAtual == META_ATINGIDA && (int)piscaAlerta != prevPiscaAlerta) {    // Atualiza pisca do alerta
    prevPiscaAlerta = (int)piscaAlerta;                                         // Salva cache
    desenharLedAlertaPalete(true, piscaAlerta);                                 // Desenha aceso/apagado
  }

  if (totalPecas != prevTotal) {                                                // Se totalizador mudou
    prevTotal = totalPecas;                                                     // Salva cache
    desenharTotalizador(totalPecas);                                            // Redesenha totalizador acima
  }

  bool operando = esteiraGirando || digitalRead(ATUADOR_Y1) || digitalRead(ATUADOR_Y2) || digitalRead(ATUADOR_Y3) || impressoraAtiva;
  if ((int)operando != prevOperando) {                                          // Só redesenha se mudou
    prevOperando = (int)operando;                                               // Salva cache
    desenharSimboloAtencao(operando);                                           // Mostra/oculta triângulo laranja
  }

  if (velocidadePct != prevVel) {                                               // Atualiza cache de velocidade (exibida no bargraf EST)
    prevVel = velocidadePct;
  }
  if (contadorPecas != prevPecas || metaPecas != prevMeta) {                    // Numeração da peça atual ao lado do magazine
    prevPecas = contadorPecas; prevMeta = metaPecas;                            // Salva cache
    tft.fillRect(60, 70, 62, 12, COR_FUNDO);                                    // Limpa área ao lado do magazine
    tft.setTextColor(COR_AMARELO, COR_FUNDO);                                   // Cor amarela
    tft.setCursor(60, 72);                                                      // Logo abaixo de TOT (y=58)
    tft.print("PCS:" + String(contadorPecas) + "/" + String(metaPecas));        // Imprime PCS:x/meta
  }
  if ((int)ledFimContagem != prevLedFim) {                                      // Sincroniza cache do LED FIM (exibido sob as caixas no palete)
    prevLedFim = (int)ledFimContagem;
  }

  if ((int)esteiraGirando != prevGirando || (int)sentidoHorario != prevSentido || offsetCorreia != prevOffsetCorreia || faseMotor != prevFaseMotor) {
    bool mudouEstadoGiro = ((int)esteiraGirando != prevGirando || (int)sentidoHorario != prevSentido);
    prevGirando = (int)esteiraGirando;
    prevSentido = (int)sentidoHorario;
    prevOffsetCorreia = offsetCorreia;
    prevFaseMotor = faseMotor;

    desenharCorreiaAnimada(esteiraGirando, offsetCorreia);
    desenharMotorRedutor(esteiraGirando, sentidoHorario, faseMotor);

    if (mudouEstadoGiro) {
      tft.fillRect(172, 56, 54, 12, COR_FUNDO);                                 // Ao lado direito de Y3 (antes do triângulo)
      tft.setTextColor(COR_TITULO, COR_FUNDO);                                  // Mesma cor do totalizador (TOT:)
      tft.setCursor(174, 58);                                                   // Mesma altura do totalizador (y=58)
      if (!esteiraGirando) tft.print("PARADA");
      else tft.print(sentidoHorario ? ">> HOR" : "<< A-H");
    }
  }

  int y1 = digitalRead(ATUADOR_Y1);
  if (y1 != prevY1) { prevY1 = y1; desenharY1(y1); }

  int y2 = digitalRead(ATUADOR_Y2);
  if (y2 != prevY2) { prevY2 = y2; desenharY2(y2); }

  if (ferramentaAtual != prevFerramenta) {
    prevFerramenta = ferramentaAtual;
    desenharSimboloFerramenta(ferramentaAtual);
  }

  int y3 = digitalRead(ATUADOR_Y3);
  if (y3 != prevY3 || (y3 && faseFerramenta != prevFaseFerramenta)) {
    prevY3 = y3;
    prevFaseFerramenta = faseFerramenta;
    desenharY3(y3);
  }

  // Botões mantêm cores fixas (DES=Verm, H=Verde, AH=Azul, RST=Amarelo) e PISCAM apenas quando acionados (físico ou app)
  unsigned long agoraBtn = millis();
  bool fasePisca = ((agoraBtn / 160) % 2 == 1);
  bool bAtivo[4] = {
    (digitalRead(BTN_DESLIGA) == LOW) || (agoraBtn < tPulsoDesliga),
    (digitalRead(BTN_HORARIO) == LOW) || (agoraBtn < tPulsoHorario),
    (digitalRead(BTN_ANTIHOR) == LOW) || (agoraBtn < tPulsoAntiHor),
    (digitalRead(BTN_RESET)   == LOW) || (agoraBtn < tPulsoReset)
  };
  bool bPisca[4] = {
    bAtivo[0] && fasePisca,
    bAtivo[1] && fasePisca,
    bAtivo[2] && fasePisca,
    bAtivo[3] && fasePisca
  };
  if (bPisca[0] != prevBtnPisca[0]) { prevBtnPisca[0] = bPisca[0]; desenharBotaoIndustrial(14,  213, 26, 26, COR_BTN_DES, COR_VERM_ESCURO, COR_BRANCO, "DES", bPisca[0]); }
  if (bPisca[1] != prevBtnPisca[1]) { prevBtnPisca[1] = bPisca[1]; desenharBotaoIndustrial(54,  213, 26, 26, COR_BTN_H,   COR_VERDE_ESCURO, COR_FUNDO,  "H",   bPisca[1]); }
  if (bPisca[2] != prevBtnPisca[2]) { prevBtnPisca[2] = bPisca[2]; desenharBotaoIndustrial(94,  213, 26, 26, COR_BTN_AH,  COR_AZUL_ESCURO, COR_BRANCO, "AH",  bPisca[2]); }
  if (bPisca[3] != prevBtnPisca[3]) { prevBtnPisca[3] = bPisca[3]; desenharBotaoIndustrial(134, 213, 26, 26, COR_BTN_RST, COR_AMAR_ESCURO, COR_FUNDO,  "RST", bPisca[3]); }

  if (velocidadePct != prevVelEstBar) {
    prevVelEstBar = velocidadePct;
    desenharBargrafVertical(188, 213, 12, 26, velocidadePct, COR_VERDE, "EST");
  }
  if (velocidadeFerrPct != prevVelFerr) {
    prevVelFerr = velocidadeFerrPct;
    desenharBargrafVertical(258, 213, 12, 26, velocidadeFerrPct, COR_AMARELO, "FRR");
  }

  if ((int)impressoraAtiva != prevBC) {
    prevBC = (int)impressoraAtiva;
    desenharImpressoraBC(impressoraAtiva);
  }

  int s1 = (digitalRead(SENSOR_SS1) == LOW) || (millis() < tPulsoSS1);
  int s2 = (digitalRead(SENSOR_SS2) == LOW) || (millis() < tPulsoSS2);
  int s3 = (digitalRead(SENSOR_SS3) == LOW) || (millis() < tPulsoSS3);
  if (s1 != prevS1) { prevS1 = s1; desenharSensorIndustrial(POS_SS1_X, true,  "SS1", s1); }
  if (s2 != prevS2) { prevS2 = s2; desenharSensorIndustrial(POS_SS2_X, false, "SS2", s2); desenharImpressoraBC(impressoraAtiva); }
  if (s3 != prevS3) { prevS3 = s3; desenharSensorIndustrial(POS_SS3_X, false, "SS3", s3); }

  if (pecasNoPalete != prevPalete) {
    prevPalete = pecasNoPalete;
    desenharPilhaPalete(pecasNoPalete);
  }

  bool pecaVisivel = (estadoAtual != PARADA && estadoAtual != META_ATINGIDA);
  if (pecaVisivel != prevPecaVisivel || (pecaVisivel && (posPecaX != prevPecaX || posPecaY != prevPecaY || pecaTemBarcode != prevPecaBarcode))) {
    if (prevPecaVisivel && prevPecaX >= 0) {
      tft.fillRect(prevPecaX, prevPecaY, 18, 24, COR_FUNDO);
      restaurarElementosSobrepostos(prevPecaX, prevPecaY, 18, 24);
    }
    if (pecaVisivel) {
      desenharCaixa(posPecaX, posPecaY, 18, 24, pecaTemBarcode);
    }
    prevPecaX = posPecaX;
    prevPecaY = posPecaY;
    prevPecaVisivel = pecaVisivel;
    prevPecaBarcode = pecaTemBarcode;
  }
}                                                                               // Fim de atualizarDisplay

String nomeEstado(EstadoEsteira est) {                                          // Traduz enum para texto
  switch (est) {
    case PARADA:                return "PARADA";
    case MUNICIANDO:            return "MUNICIA Y1";
    case TRANSPORTANDO_ATE_SS1: return "P/ FERR 01";
    case DELAY_POS_SS1:         return "DELAY SS1";
    case FIXANDO_PECA:          return "FIXA Y2";
    case MARCANDO_PECA:         return "FERR. 01";
    case RECUANDO_MARCADOR:     return "RECUA Y3";
    case TRANSPORTANDO_ATE_SS2: return "P/ IMPRESS";
    case IMPRIMINDO_BARRAS:     return "IMPR. BC";
    case TRANSPORTANDO_ATE_SS3: return "P/ PALETE";
    case CAINDO_PALETE:         return "EMPILHANDO";
    case MANUAL_ANTIHORARIO:    return "REVERSO";
    case META_ATINGIDA:         return "FIM LOTE";
    default:                    return "ERRO";
  }
}                                                                               // Fim de nomeEstado
