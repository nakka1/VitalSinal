/*
 * VitalSinal — Estação de triagem de sinais vitais (ESP32) — versão simplificada
 * Projeto de Comunidade Integrada — Sistemas Embarcados — Unijorge 2026
 * ODS 18 (Igualdade Étnico-Racial) — eixo saúde
 *
 * Hardware: só o ESP32 e o sensor MAX30102 (FC e SpO2), ligados por 4 jumpers.
 * A enfermeira digita no celular a PA e a temperatura medidas com os aparelhos
 * dela; o ESP32 mede FC e SpO2, classifica, mostra o resultado na página
 * e grava logs CSV na flash. O celular é a tela do sistema.
 *
 * AVISO: protótipo educacional. NÃO é dispositivo médico e não substitui
 * equipamento homologado nem a avaliação do profissional de saúde.
 *
 * Biblioteca (Gerenciador de Bibliotecas da Arduino IDE), só para o modo real:
 *   - SparkFun MAX3010x Pulse and Proximity Sensor Library
 * Placa: "ESP32 Dev Module" (pacote esp32 da Espressif, 2.x ou 3.x)
 */

// 1 = potenciômetros no lugar do sensor (Wokwi / sem sensor) — troque para 1 só para simular
// 0 = sensor real MAX30102
#define MODO_SIMULACAO 0

#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include "tipos.h"
#include "frequencia.h"

#if !MODO_SIMULACAO
#include <Wire.h>
#include "MAX30105.h"
#include "spo2_algorithm.h"
#endif

// ---------------- Pinos ----------------
#define PINO_LED       2    // LED azul da própria placa: aceso durante a medição
#define PINO_POT_FC    34   // simulação
#define PINO_POT_SPO2  35   // simulação

// ---------------- Rede ----------------
#if MODO_SIMULACAO
const char* WIFI_SSID  = "Wokwi-GUEST";   // Wokwi só oferece modo estação
const char* WIFI_SENHA = "";
#else
const char* AP_SSID  = "VitalSinal";      // rede própria, sem internet
const char* AP_SENHA = "triagem2026";     // troque antes do uso em campo
#endif

// ---------------- Limiares (validar com a enfermeira responsável) ----------------
const int   SPO2_ALERTA        = 92;    // < 92: vermelho
const int   SPO2_ATENCAO       = 95;    // 92–94: amarelo
const int   SPO2_INCERTEZA_MAX = 96;    // 92–96: aviso de possível superestimação
const float TEMP_FEBRE         = 37.8;  // amarelo
const float TEMP_FEBRE_ALTA    = 39.0;  // vermelho
const float TEMP_URGENCIA_DF   = 38.0;  // vermelho se doença falciforme
const int   FC_MIN = 50, FC_MAX = 100;            // fora: amarelo
const int   FC_CRIT_MIN = 40, FC_CRIT_MAX = 130;  // fora: vermelho

// ---------------- Objetos globais ----------------
WebServer servidor(80);
Medicao ultima;
Nivel nivelAtual = VERDE;
String alertaTexto = "Pronto";
unsigned long contadorTriagens = 0;
bool sensorOk = true;          // false se o MAX30102 não responder no boot
String motivoFalha = "";       // motivo da última leitura que falhou (mostrado na página)

#if !MODO_SIMULACAO
MAX30105 sensorOptico;
uint32_t bufIR[100];
uint32_t bufRed[100];
uint32_t irTotal[500];          // as 5 janelas emendadas (20 s contínuos) para calcular a FC
uint8_t ledAmp = 60;            // corrente dos LEDs do sensor (passos de ~0,2 mA), ajustada a cada medição
#endif
String diagnostico = "";        // números da última medição, mostrados na página em caso de falha
const int   QUALIDADE_MIN = 60;      // abaixo disso a leitura é descartada como sinal instável
const uint32_t IR_SATURADO = 250000; // perto do máximo do ADC de 18 bits: dedo apertado demais

// =====================================================================
// Utilidades
// =====================================================================
void piscarLed(int vezes, int duracao_ms) {
  for (int i = 0; i < vezes; i++) {
    digitalWrite(PINO_LED, HIGH); delay(duracao_ms);
    digitalWrite(PINO_LED, LOW);  delay(duracao_ms);
  }
}

void registrarEvento(const String& tipo, const String& detalhe) {
  File f = LittleFS.open("/eventos.csv", FILE_APPEND);
  if (!f) return;
  f.printf("%lu;%s;%s\n", millis() / 1000, tipo.c_str(), detalhe.c_str());
  f.close();
  Serial.printf("[evento] %s: %s\n", tipo.c_str(), detalhe.c_str());
}

void garantirCabecalhos() {
  if (!LittleFS.exists("/triagens.csv")) {
    File f = LittleFS.open("/triagens.csv", FILE_WRITE);
    f.println("registro;datahora;codigo;idade;sexo;raca_cor;doenca_falciforme;"
              "fc_bpm;spo2_pct;temp_c;pas;pad;classe_pa;nivel;alerta;qualidade_pct;ir_medio");
    f.close();
  }
  if (!LittleFS.exists("/eventos.csv")) {
    File f = LittleFS.open("/eventos.csv", FILE_WRITE);
    f.println("uptime_s;tipo;detalhe");
    f.close();
  }
}

int mediana(int* v, int n) {
  for (int i = 1; i < n; i++) {           // ordenação por inserção
    int x = v[i], j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  return v[n / 2];
}

// =====================================================================
// Leitura do sensor (FC e SpO2). A temperatura vem do formulário.
// =====================================================================
#if MODO_SIMULACAO
Medicao medir() {
  digitalWrite(PINO_LED, HIGH);
  delay(1500);
  Medicao m;
  m.fc   = map(analogRead(PINO_POT_FC),   0, 4095, 35, 150);
  m.spo2 = map(analogRead(PINO_POT_SPO2), 0, 4095, 85, 100);
  m.qualidade = 100;
  m.valida = true;
  m.uptime_s = millis() / 1000;
  digitalWrite(PINO_LED, LOW);
  return m;
}
#else
// Coleta uma janela de 100 amostras (4 s a 25 Hz efetivos) e roda o algoritmo Maxim.
// Retorna false se o dedo sair do sensor durante a coleta.
bool janelaOptica(int32_t& spo2, int8_t& spo2Ok, int32_t& fc, int8_t& fcOk) {
  for (int i = 0; i < 100; i++) {
    while (!sensorOptico.available()) sensorOptico.check();
    // getFIFO* lê as amostras em ordem; getRed()/getIR() devolvem sempre a mais recente
    // e podem repetir ou pular amostras
    bufRed[i] = sensorOptico.getFIFORed();
    bufIR[i]  = sensorOptico.getFIFOIR();
    sensorOptico.nextSample();
    if (bufIR[i] < 50000) return false;   // dedo ausente
  }
  maxim_heart_rate_and_oxygen_saturation(bufIR, 100, bufRed, &spo2, &spo2Ok, &fc, &fcOk);
  return true;
}

// Média de n amostras novas de IR, lidas em ordem da FIFO. 0 se o sensor parar de responder.
uint32_t mediaIR(int n) {
  uint64_t s = 0;
  int k = 0;
  unsigned long t0 = millis();
  while (k < n) {
    if (millis() - t0 > 2000) return 0;
    sensorOptico.check();
    while (sensorOptico.available() && k < n) {
      s += sensorOptico.getFIFOIR();
      sensorOptico.nextSample();
      k++;
    }
  }
  return (uint32_t)(s / n);
}

void aplicarLuz(uint8_t amp) {
  ledAmp = amp;
  sensorOptico.setPulseAmplitudeRed(amp);
  sensorOptico.setPulseAmplitudeIR(amp);
}

// Ajusta a luz para a reflexão ficar entre 100 000 e 200 000 (máximo 262 143). Pele mais escura,
// dedo grosso ou frio refletem menos luz e precisam de mais corrente para o pulso aparecer.
// Leva de 1 a 5 s e também dá tempo para o dedo assentar no sensor.
void ajustarLuz() {
  mediaIR(10);                                 // descarta a transição de encostar o dedo
  for (int t = 0; t < 6; t++) {
    uint32_t dc = mediaIR(10);
    if (dc == 0) return;
    int novo = ledAmp;
    if (dc < 100000) novo = ledAmp * 3 / 2 + 1;
    else if (dc > 200000) novo = ledAmp * 2 / 3;
    if (novo > 255) novo = 255;
    if (novo < 10) novo = 10;
    if (novo == ledAmp) return;
    aplicarLuz((uint8_t)novo);
    mediaIR(10);                               // descarta amostras da troca de corrente
  }
}

// Espera o dedo por até 15 s. Devolve false se ninguém encostar.
bool esperarDedo() {
  aplicarLuz(60);
  unsigned long t0 = millis();
  while (sensorOptico.getIR() < 50000) {
    if (millis() - t0 > 15000) return false;
    piscarLed(1, 100);
  }
  return true;
}

Medicao medir() {
  Medicao m;
  motivoFalha = "";
  diagnostico = "";
  if (!sensorOk) {
    motivoFalha = "max30102_ausente";
    return m;
  }
  if (!esperarDedo()) {
    motivoFalha = "dedo_ausente";
    registrarEvento("erro", "dedo_ausente");
    return m;                                  // m.valida == false
  }
  digitalWrite(PINO_LED, HIGH);
  ajustarLuz();

  const int JANELAS = 5;
  int spo2s[JANELAS];
  int nSpo2 = 0;
  for (int j = 0; j < JANELAS; j++) {
    int32_t spo2, fc; int8_t spo2Ok, fcOk;
    if (!janelaOptica(spo2, spo2Ok, fc, fcOk)) {
      digitalWrite(PINO_LED, LOW);
      motivoFalha = "dedo_removido";
      registrarEvento("erro", "dedo_removido");
      return m;
    }
    for (int i = 0; i < 100; i++) irTotal[j * 100 + i] = bufIR[i];
    // da Maxim só aproveitamos a SpO2; a FC dela costuma dobrar com ruído
    if (spo2Ok && spo2 >= 70 && spo2 <= 100) spo2s[nSpo2++] = spo2;
  }
  digitalWrite(PINO_LED, LOW);

  uint64_t soma = 0;
  for (int i = 0; i < 500; i++) soma += irTotal[i];
  m.irMedio = (uint32_t)(soma / 500);
  if (m.irMedio > IR_SATURADO) {
    motivoFalha = "saturado";
    registrarEvento("erro", "saturado");
    return m;
  }

  m.fc = estimarFC(irTotal, 500, 25.0f, m.qualidade);   // 100 sps com média de 4 = 25 Hz
  diagnostico = "FC estimada " + String(m.fc) + " bpm &middot; qualidade " + String(m.qualidade) +
                "% &middot; luz IR media " + String(m.irMedio) + " &middot; SpO2 validas " +
                String(nSpo2) + "/5 &middot; corrente do LED " + String(ledAmp);
  Serial.printf("FC=%d qualidade=%d%% IR medio=%lu SpO2 validas=%d LED=%d\n",
                m.fc, m.qualidade, (unsigned long)m.irMedio, nSpo2, ledAmp);
  if (m.fc == 0 || m.qualidade < QUALIDADE_MIN || nSpo2 < 2) {
    motivoFalha = "sinal_instavel";
    registrarEvento("erro", String("sinal_instavel_q") + m.qualidade);
    return m;
  }

  m.spo2 = mediana(spo2s, nSpo2);
  m.valida = true;
  m.uptime_s = millis() / 1000;
  return m;
}
#endif

// =====================================================================
// Classificação
// =====================================================================
// Diretriz Brasileira de Hipertensão Arterial 2020: vale a maior categoria entre PAS e PAD
String classificarPA(int pas, int pad, Nivel& nivel) {
  int cat;
  if      (pas >= 180 || pad >= 110) cat = 5;
  else if (pas >= 160 || pad >= 100) cat = 4;
  else if (pas >= 140 || pad >= 90)  cat = 3;
  else if (pas >= 130 || pad >= 85)  cat = 2;
  else if (pas >= 120 || pad >= 80)  cat = 1;
  else                               cat = 0;
  const char* nomes[] = {"PA otima", "PA normal", "Pre-hipertensao",
                         "HA estagio 1", "HA estagio 2", "HA estagio 3"};
  nivel = (cat >= 5) ? VERMELHO : (cat >= 2) ? AMARELO : VERDE;
  return String(nomes[cat]);
}

Nivel pior(Nivel a, Nivel b) { return (a > b) ? a : b; }

// Classifica FC, SpO2 e temperatura. falciforme = marcado no formulário.
Nivel classificarSinais(const Medicao& m, bool falciforme, String& alerta) {
  Nivel n = VERDE;
  alerta = "";
  if (m.spo2 < SPO2_ALERTA)        { n = pior(n, VERMELHO); alerta += "SpO2 baixa. "; }
  else if (m.spo2 < SPO2_ATENCAO)  { n = pior(n, AMARELO);  alerta += "SpO2 limitrofe. "; }
  if (m.spo2 >= SPO2_ALERTA && m.spo2 <= SPO2_INCERTEZA_MAX)
    alerta += "Confirmar SpO2 (pele escura pode superestimar). ";

  if (falciforme && m.temp >= TEMP_URGENCIA_DF) { n = pior(n, VERMELHO); alerta += "FEBRE EM DOENCA FALCIFORME. "; }
  else if (m.temp >= TEMP_FEBRE_ALTA)           { n = pior(n, VERMELHO); alerta += "Febre alta. "; }
  else if (m.temp >= TEMP_FEBRE)                { n = pior(n, AMARELO);  alerta += "Febre. "; }

  if (m.fc < FC_CRIT_MIN || m.fc > FC_CRIT_MAX) { n = pior(n, VERMELHO); alerta += "FC critica. "; }
  else if (m.fc < FC_MIN || m.fc > FC_MAX)      { n = pior(n, AMARELO);  alerta += "FC alterada. "; }

  if (alerta.length() == 0) alerta = "Sinais dentro da faixa";
  return n;
}

// =====================================================================
// Páginas web (o celular é a tela do sistema)
// =====================================================================
const char CSS[] PROGMEM = R"(
<meta name='viewport' content='width=device-width,initial-scale=1'>
<style>
body{font-family:sans-serif;max-width:480px;margin:auto;padding:16px;background:#fafafa;color:#222}
h1{font-size:22px}.card{background:#fff;border-radius:8px;padding:12px;margin:12px 0;box-shadow:0 1px 3px #0002}
.v{color:#1b7f3b}.a{color:#b58100}.r{color:#c0262d}label{display:block;margin-top:8px}
input,select{width:100%;padding:8px;font-size:16px;box-sizing:border-box}
button{margin-top:12px;width:100%;padding:12px;font-size:16px;background:#1d4e89;color:#fff;border:0;border-radius:6px}
button:disabled{background:#888}small{color:#666}
table{width:100%;border-collapse:collapse}td,th{border-bottom:1px solid #ddd;padding:4px;text-align:left}
.big{font-size:20px;line-height:1.5}
</style>)";

String classeNivel(Nivel n) { return n == VERDE ? "v" : n == AMARELO ? "a" : "r"; }

String nomeNivel(Nivel n) { return n == VERDE ? "VERDE" : n == AMARELO ? "AMARELO" : "VERMELHO"; }

// Texto que aparece no celular para cada motivo de falha (o que antes só saía no Monitor Serial)
String explicarFalha(const String& motivo) {
  if (motivo == "dedo_ausente")     return "Nenhum dedo detectado em 15 s. Apoie o dedo no sensor logo depois de tocar em Medir.";
  if (motivo == "dedo_removido")    return "O dedo saiu do sensor durante a medicao. Mantenha o dedo parado por cerca de 20 s.";
  if (motivo.startsWith("sinal_instavel"))
    return "Sinal de pulso fraco ou instavel. Apoie a ponta do dedo de leve, sem apertar, com a mao parada "
           "e apoiada na mesa, longe de luz forte. Maos frias tambem atrapalham.";
  if (motivo == "saturado")         return "Luz do sensor saturada: o dedo esta apertando demais. Apoie de leve, sem pressionar.";
  if (motivo == "max30102_ausente") return "Sensor nao encontrado. Desligue, confira os 4 fios (VIN-3V3, GND, SDA-21, SCL-22) e ligue de novo.";
  return "Leitura falhou.";
}

String descreverEvento(const String& tipo, const String& detalhe) {
  if (tipo == "boot") return "Dispositivo ligado";
  if (tipo == "triagem") {                       // detalhe = registro_N_nivel_X
    int p = detalhe.indexOf("_nivel_");
    if (p < 0) return "Triagem salva";
    Nivel n = (Nivel)detalhe.substring(p + 7).toInt();
    return "<span class='" + classeNivel(n) + "'>Triagem #" + detalhe.substring(9, p) +
           " salva (" + nomeNivel(n) + ")</span>";
  }
  if (tipo == "erro" && detalhe.startsWith("sinal_instavel_q"))
    return "<span class='r'>Erro: sinal de pulso fraco (qualidade " + detalhe.substring(16) + "%)</span>";
  if (tipo == "erro") return "<span class='r'>Erro: " + explicarFalha(detalhe) + "</span>";
  if (tipo == "limpeza") return "Registros de teste apagados";
  if (tipo == "teste_sinal") {                  // detalhe = qNN_fcNN_ipN.NN
    String d = detalhe;
    d.replace("q", "qualidade ");
    d.replace("_fc", "%, FC ");
    d.replace("_ip", " bpm, amplitude ");
    return "Teste de sinal: " + d + "%";
  }
  return tipo + ": " + detalhe;
}

// Últimos n eventos do eventos.csv, do mais recente para o mais antigo, como itens <li>
String ultimosEventos(int n) {
  const int MAX_EV = 10;
  if (n > MAX_EV) n = MAX_EV;
  String linhas[MAX_EV];
  int total = 0;
  File f = LittleFS.open("/eventos.csv", FILE_READ);
  if (!f) return "";
  f.readStringUntil('\n');                       // cabeçalho
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length()) linhas[total++ % n] = l;
  }
  f.close();
  String h;
  for (int k = 0; k < n && k < total; k++) {
    String l = linhas[(total - 1 - k) % n];
    int a = l.indexOf(';'), b = l.indexOf(';', a + 1);
    if (a < 0 || b < 0) continue;
    unsigned long s = l.substring(0, a).toInt();
    h += "<li>" + descreverEvento(l.substring(a + 1, b), l.substring(b + 1)) +
         " <small>(" + String(s / 60) + " min " + String(s % 60) + " s apos ligar)</small></li>";
  }
  return h;
}

String escaparHtml(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace(">", "&gt;");
  s.replace("'", "&#39;"); s.replace("\"", "&quot;");
  return s;
}

const char AO_ENVIAR[] = "var b=document.getElementById('bt');b.disabled=true;"
                         "b.innerText='Medindo... mantenha o dedo no sensor';";

void paginaInicial() {
  String h = "<!doctype html><html><head><meta charset='utf-8'>";
  h += FPSTR(CSS);
  h += "<title>VitalSinal</title></head><body><h1>VitalSinal</h1>";

  if (!sensorOk) {
    h += "<div class='card'><b class='r'>Sensor nao encontrado.</b><p>" + explicarFalha("max30102_ausente") +
         "</p></div>";
  }
  if (servidor.hasArg("ok")) {
    h += "<div class='card'><b class='v'>Triagem #" + escaparHtml(servidor.arg("ok")) +
         " salva com sucesso.</b></div>";
  }

  if (contadorTriagens > 0 && ultima.valida) {
    h += "<div class='card'><b>Triagem #" + String(contadorTriagens) + " — " + nomeNivel(nivelAtual) +
         "</b><div class='big'>"
         "FC: " + String(ultima.fc) + " bpm<br>SpO2: " + String(ultima.spo2) +
         " %<br>Temperatura: " + String(ultima.temp, 1) + " &deg;C</div>"
         "<span class='" + classeNivel(nivelAtual) + "'><b>" + alertaTexto + "</b></span>"
         "<br><small>Qualidade do sinal: " + String(ultima.qualidade) + "% &middot; IR medio: " +
         String(ultima.irMedio) + "</small></div>";
  }

  h += "<form class='card' method='POST' action='/registrar' onsubmit=\"";
  h += AO_ENVIAR;
  h += "\"><b>Nova triagem</b>"
       "<input type='hidden' name='datahora' id='dh'>"
       "<label>Codigo anonimo<input name='codigo' required placeholder='ex.: T-014'></label>"
       "<label>Idade<input name='idade' type='number' min='0' max='120' required></label>"
       "<label>Sexo<select name='sexo'><option>Feminino</option><option>Masculino</option>"
       "<option>Outro/Nao informado</option></select></label>"
       "<label>Raca/cor autodeclarada (IBGE)<select name='raca'><option>Preta</option>"
       "<option>Parda</option><option>Branca</option><option>Amarela</option>"
       "<option>Indigena</option><option>Nao declarada</option></select></label>"
       "<label><input type='checkbox' name='df' value='1' style='width:auto'> "
       "Pessoa com doenca falciforme</label>"
       "<label>PA sistolica (mmHg)<input name='pas' type='number' min='60' max='260' required></label>"
       "<label>PA diastolica (mmHg)<input name='pad' type='number' min='30' max='160' required></label>"
       "<label>Temperatura (&deg;C)<input name='temp' type='number' step='0.1' min='30' max='45' required></label>"
       "<button id='bt'>Medir FC e SpO2 e salvar</button>"
       "<small>Ao tocar, coloque o dedo da pessoa no sensor e aguarde cerca de 20 s. "
       "PA e temperatura medidas com os aparelhos digitais. Nao registre nome nem documento.</small>"
       "</form>";

  h += "<div class='card'><b>Status</b><br>Sensor: " +
       String(sensorOk ? "<span class='v'>OK</span>" : "<span class='r'>nao encontrado</span>") +
       " &middot; Triagens salvas: " + String(contadorTriagens) +
       "<br><br><b>Ultimos eventos</b><ul>" + ultimosEventos(5) + "</ul></div>";

  h += "<div class='card'><a href='/sinal' onclick=\"this.innerText='Medindo... mantenha o dedo no sensor por 15 s'\">"
       "Testar sinal do sensor (grafico)</a></div>";
  h += "<div class='card'><a href='/resumo'>Resumo por raca/cor</a> &middot; "
       "<a href='/triagens.csv'>Baixar triagens.csv</a> &middot; "
       "<a href='/eventos.csv'>Baixar eventos.csv</a>"
       "<form method='POST' action='/apagar' onsubmit=\"return confirm('Apagar todas as triagens e eventos? "
       "Use so para limpar os testes, antes do dia de campo.');\">"
       "<button style='background:#c0262d'>Apagar registros de teste</button></form></div>";
  // data e hora vêm do celular, pois o ESP32 em modo AP não tem relógio de rede
  h += "<script>document.getElementById('dh').value=new Date().toLocaleString('sv-SE');</script>";
  h += "</body></html>";
  servidor.send(200, "text/html; charset=utf-8", h);
}

String limpar(String s) {             // evita quebrar o CSV
  s.replace(";", ","); s.replace("\n", " "); s.replace("\r", " ");
  return s.substring(0, 40);
}

void registrarTriagem() {
  bool df  = servidor.hasArg("df");
  int  pas = servidor.arg("pas").toInt();
  int  pad = servidor.arg("pad").toInt();
  String t = servidor.arg("temp");
  t.replace(",", ".");

  ultima = medir();                   // a página fica aguardando durante a medição
  if (!ultima.valida) {
    // Página de falha: explica o motivo e permite medir de novo sem redigitar o formulário
    String h = "<!doctype html><html><head><meta charset='utf-8'>";
    h += FPSTR(CSS);
    h += "<title>Leitura falhou</title></head><body><h1>VitalSinal</h1><div class='card'>"
         "<b class='r'>Leitura falhou. Nada foi salvo.</b><p>" + explicarFalha(motivoFalha) + "</p>";
    if (diagnostico.length())
      h += "<p><small>Diagnostico: " + diagnostico + ". A qualidade precisa ser de pelo menos " +
           String(QUALIDADE_MIN) + "%. Use <a href='/sinal'>Testar sinal do sensor</a> para ver o grafico do pulso.</small></p>";
    if (sensorOk) {
      h += "<form method='POST' action='/registrar' onsubmit=\"";
      h += AO_ENVIAR;
      h += "\">";
      for (int i = 0; i < servidor.args(); i++) {
        if (servidor.argName(i) == "plain") continue;
        h += "<input type='hidden' name='" + escaparHtml(servidor.argName(i)) +
             "' value='" + escaparHtml(servidor.arg(i)) + "'>";
      }
      h += "<button id='bt'>Medir de novo (mesmos dados)</button></form>";
    }
    h += "<p><a href='/'>Voltar ao inicio</a></p></div></body></html>";
    servidor.send(200, "text/html; charset=utf-8", h);
    return;
  }
  ultima.temp = t.toFloat();

  String alertaSinais;
  Nivel nSinais = classificarSinais(ultima, df, alertaSinais);
  Nivel nPA;
  String classePA = classificarPA(pas, pad, nPA);
  nivelAtual  = pior(nSinais, nPA);
  alertaTexto = classePA + ". " + alertaSinais;

  contadorTriagens++;
  File f = LittleFS.open("/triagens.csv", FILE_APPEND);
  if (f) {
    f.printf("%lu;%s;%s;%d;%s;%s;%d;%d;%d;%.1f;%d;%d;%s;%d;%s;%d;%lu\n",
             contadorTriagens, limpar(servidor.arg("datahora")).c_str(),
             limpar(servidor.arg("codigo")).c_str(), servidor.arg("idade").toInt(),
             limpar(servidor.arg("sexo")).c_str(), limpar(servidor.arg("raca")).c_str(),
             df ? 1 : 0, ultima.fc, ultima.spo2, ultima.temp, pas, pad,
             classePA.c_str(), (int)nivelAtual, alertaTexto.c_str(),
             ultima.qualidade, (unsigned long)ultima.irMedio);
    f.close();
  }
  registrarEvento("triagem", String("registro_") + contadorTriagens + "_nivel_" + (int)nivelAtual);
  if (nivelAtual == VERMELHO) piscarLed(5, 150);

  servidor.sendHeader("Location", String("/?ok=") + contadorTriagens);   // mostra "salva com sucesso"
  servidor.send(303);
}

// Conta triagens por raça/cor e nível, lendo o CSV da flash
void paginaResumo() {
  const char* racas[] = {"Preta", "Parda", "Branca", "Amarela", "Indigena", "Nao declarada"};
  int total[6] = {0}, amarelo[6] = {0}, vermelho[6] = {0}, spo2Incerta[6] = {0};

  File f = LittleFS.open("/triagens.csv", FILE_READ);
  if (f) {
    f.readStringUntil('\n');          // cabeçalho
    while (f.available()) {
      String linha = f.readStringUntil('\n');
      String campos[15]; int c = 0, ini = 0;
      for (int i = 0; i <= (int)linha.length() && c < 15; i++) {
        if (i == (int)linha.length() || linha[i] == ';') { campos[c++] = linha.substring(ini, i); ini = i + 1; }
      }
      if (c < 15) continue;
      for (int r = 0; r < 6; r++) {
        if (campos[5] == racas[r]) {
          total[r]++;
          int nv = campos[13].toInt();
          if (nv == AMARELO) amarelo[r]++;
          if (nv == VERMELHO) vermelho[r]++;
          int s = campos[8].toInt();
          if (s >= SPO2_ALERTA && s <= SPO2_INCERTEZA_MAX) spo2Incerta[r]++;
        }
      }
    }
    f.close();
  }

  String h = "<!doctype html><html><head><meta charset='utf-8'>";
  h += FPSTR(CSS);
  h += "<title>Resumo</title></head><body><h1>Resumo por raca/cor</h1><div class='card'><table>"
       "<tr><th>Raca/cor</th><th>Total</th><th class='a'>Amarelo</th><th class='r'>Vermelho</th>"
       "<th>SpO2 92-96</th></tr>";
  for (int r = 0; r < 6; r++) {
    h += "<tr><td>" + String(racas[r]) + "</td><td>" + total[r] + "</td><td>" + amarelo[r] +
         "</td><td>" + vermelho[r] + "</td><td>" + spo2Incerta[r] + "</td></tr>";
  }
  h += "</table></div><a href='/'>Voltar</a></body></html>";
  servidor.send(200, "text/html; charset=utf-8", h);
}

// Apaga triagens e eventos (para limpar os testes antes do dia de campo)
void apagarRegistros() {
  LittleFS.remove("/triagens.csv");
  LittleFS.remove("/eventos.csv");
  garantirCabecalhos();
  contadorTriagens = 0;
  ultima = Medicao();
  registrarEvento("limpeza", "registros_apagados");
  servidor.sendHeader("Location", "/");
  servidor.send(303);
}

// Diagnóstico: mede 10 s e desenha o pulso no celular, sem salvar nada.
// Um sinal bom mostra uma onda regular por batimento; linha reta ou serrilhada indica dedo mal
// posicionado, pressão demais, luz forte ou sensor com defeito.
void paginaSinal() {
  String h = "<!doctype html><html><head><meta charset='utf-8'>";
  h += FPSTR(CSS);
  h += "<title>Sinal do sensor</title></head><body><h1>Sinal do sensor</h1><div class='card'>";
#if MODO_SIMULACAO
  h += "<p>Disponivel apenas com o sensor real (MODO_SIMULACAO 0).</p>";
#else
  const int N = 250;                           // 10 s a 25 Hz
  bool ok = true;
  if (!sensorOk) {
    h += "<p class='r'>" + explicarFalha("max30102_ausente") + "</p>";
    ok = false;
  } else if (!esperarDedo()) {
    h += "<p class='r'>Nenhum dedo detectado em 15 s. Toque no link e apoie o dedo logo em seguida.</p>";
    ok = false;
  }
  if (ok) {
    digitalWrite(PINO_LED, HIGH);
    ajustarLuz();
    for (int i = 0; i < N && ok; i++) {
      unsigned long t0 = millis();
      while (!sensorOptico.available()) {
        sensorOptico.check();
        if (millis() - t0 > 1000) { ok = false; break; }
      }
      if (!ok) break;
      irTotal[i] = sensorOptico.getFIFOIR();
      sensorOptico.nextSample();
      if (irTotal[i] < 50000) ok = false;
    }
    digitalWrite(PINO_LED, LOW);
    if (!ok) h += "<p class='r'>O dedo saiu do sensor durante o teste. Tente de novo sem mexer.</p>";
  }
  if (ok) {
    int q;
    int fc = estimarFC(irTotal, N, 25.0f, q);
    // pulso sem a linha de base (média móvel de 1 s), invertido para o batimento subir
    const int MEIA = 12;
    static float y[N];
    float ymin = 1e9, ymax = -1e9;
    double somaDC = 0;
    for (int i = MEIA; i < N - MEIA; i++) {
      double s = 0;
      for (int k = -MEIA; k <= MEIA; k++) s += irTotal[i + k];
      y[i] = -((float)irTotal[i] - (float)(s / (2 * MEIA + 1)));
      somaDC += irTotal[i];
      if (y[i] < ymin) ymin = y[i];
      if (y[i] > ymax) ymax = y[i];
    }
    float dc = somaDC / (N - 2 * MEIA);
    float picoAPico = ymax - ymin;
    float indicePerfusao = dc > 0 ? 100.0f * picoAPico / dc : 0;   // amplitude do pulso em % da luz
    String pontos;
    for (int i = MEIA; i < N - MEIA; i++) {
      float px = 10 + (float)(i - MEIA) * 580.0f / (N - 2 * MEIA - 1);
      float py = (picoAPico > 0) ? 150 - (y[i] - ymin) / picoAPico * 140 : 80;
      pontos += String(px, 1) + "," + String(py, 1) + " ";
    }
    h += "<svg viewBox='0 0 600 160' style='width:100%;background:#fff;border:1px solid #ddd'>"
         "<polyline fill='none' stroke='#c0262d' stroke-width='2' points='" + pontos + "'/></svg>"
         "<p><small>10 segundos de sinal; cada onda deveria ser um batimento.</small></p>";
    h += "<p>FC estimada: <b>" + String(fc) + " bpm</b><br>Qualidade: <b class='" +
         String(q >= QUALIDADE_MIN ? "v" : "r") + "'>" + String(q) + "%</b> (minimo " + String(QUALIDADE_MIN) +
         "%)<br>Luz refletida: " + String((uint32_t)dc) + " (ideal 100 000 a 200 000)<br>Amplitude do pulso: " +
         String(indicePerfusao, 2) + "% da luz<br>Corrente do LED: " + String(ledAmp) + " de 255</p>";
    if (q >= QUALIDADE_MIN)
      h += "<p class='v'>Sinal bom. As triagens devem funcionar assim.</p>";
    else if (indicePerfusao < 0.1f)
      h += "<p class='r'>Pulso quase invisivel. Apoie a ponta do dedo (polpa) de leve sobre a janela do sensor, "
           "sem apertar; aqueca a mao se estiver fria; cubra o sensor da luz ambiente.</p>";
    else
      h += "<p class='r'>Pulso visivel, mas irregular. Mantenha a mao parada e apoiada na mesa durante toda a leitura.</p>";
    registrarEvento("teste_sinal", String("q") + q + "_fc" + fc + "_ip" + String(indicePerfusao, 2));
  }
#endif
  h += "<p><a href='/sinal'>Testar de novo</a> &middot; <a href='/'>Voltar ao inicio</a></p></div></body></html>";
  servidor.send(200, "text/html; charset=utf-8", h);
}

void enviarArquivo(const char* caminho) {
  File f = LittleFS.open(caminho, FILE_READ);
  if (!f) { servidor.send(404, "text/plain", "Arquivo nao encontrado"); return; }
  servidor.streamFile(f, "text/csv");
  f.close();
}

// =====================================================================
// setup / loop
// =====================================================================
void setup() {
  Serial.begin(115200);
  pinMode(PINO_LED, OUTPUT);

  if (!LittleFS.begin(true)) Serial.println("Falha ao montar LittleFS");
  garantirCabecalhos();

  // Continua a numeração das triagens já salvas, mesmo depois de desligar
  File ft = LittleFS.open("/triagens.csv", FILE_READ);
  if (ft) {
    ft.readStringUntil('\n');                  // cabeçalho
    while (ft.available()) if (ft.readStringUntil('\n').length() > 1) contadorTriagens++;
    ft.close();
  }

#if !MODO_SIMULACAO
  Wire.begin(21, 22);
  if (!sensorOptico.begin(Wire, I2C_SPEED_FAST)) {
    // Sem travar: a rede e a página continuam no ar mostrando o erro no celular
    sensorOk = false;
    Serial.println("ERRO: MAX30102 nao encontrado, verifique as ligacoes");
    registrarEvento("erro", "max30102_ausente");
  } else {
    // brilho LED, média de 4, modo Red+IR, 100 Hz, pulso 411 us, faixa ADC 4096
    sensorOptico.setup(60, 4, 2, 100, 411, 4096);
  }
  WiFi.softAP(AP_SSID, AP_SENHA);
  String ip = WiFi.softAPIP().toString();
#else
  WiFi.begin(WIFI_SSID, WIFI_SENHA);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(250);
  String ip = WiFi.localIP().toString();
#endif

  servidor.on("/", HTTP_GET, paginaInicial);
  servidor.on("/registrar", HTTP_POST, registrarTriagem);
  servidor.on("/resumo", HTTP_GET, paginaResumo);
  servidor.on("/apagar", HTTP_POST, apagarRegistros);
  servidor.on("/sinal", HTTP_GET, paginaSinal);
  servidor.on("/triagens.csv", HTTP_GET, []() { enviarArquivo("/triagens.csv"); });
  servidor.on("/eventos.csv", HTTP_GET, []() { enviarArquivo("/eventos.csv"); });
  // Abrir /registrar direto (recarregar, voltar, autocompletar) ou qualquer endereço
  // desconhecido leva de volta à página inicial, em vez de "Not found".
  servidor.on("/registrar", HTTP_GET, []() { servidor.sendHeader("Location", "/"); servidor.send(303); });
  servidor.onNotFound([]() { servidor.sendHeader("Location", "/"); servidor.send(303); });
  servidor.begin();

  registrarEvento("boot", "ip_" + ip);
  piscarLed(2, 200);                           // duas piscadas = pronto
  Serial.println("Pronto. Abra http://" + ip);
#if MODO_SIMULACAO
  Serial.println("Simulacao: ajuste os potenciometros e digite m no Serial para medir.");
#endif
}

void loop() {
  servidor.handleClient();
  if (!sensorOk) digitalWrite(PINO_LED, (millis() / 500) % 2);   // piscando devagar = sensor ausente

#if MODO_SIMULACAO
  // No Wokwi a página web não é acessível sem gateway; o Serial faz a demonstração.
  if (Serial.available() && Serial.read() == 'm') {
    ultima = medir();
    ultima.temp = 36.5;
    nivelAtual = classificarSinais(ultima, false, alertaTexto);
    Serial.printf("FC=%d SpO2=%d Temp=%.1f | nivel=%d | %s\n", ultima.fc, ultima.spo2,
                  ultima.temp, (int)nivelAtual, alertaTexto.c_str());
    registrarEvento("medicao_simulada", String("fc_") + ultima.fc + "_spo2_" + ultima.spo2);
  }
#endif
}
