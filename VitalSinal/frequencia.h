// Estimativa da frequência cardíaca por autocorrelação do sinal infravermelho (IR) do MAX30102.
// Substitui a FC do algoritmo da Maxim, que costuma contar ruído ou a onda dicrótica como
// batimento extra e dobrar o valor. C++ puro, sem dependências do Arduino (testável no PC).
//
// Versão 2: avalia trechos de 8 s e usa o mais limpo, e limita picos isolados. Assim o
// "assentamento" do dedo no começo da medição ou um movimento no meio não derrubam a leitura.
#pragma once
#include <math.h>
#include <stdint.h>

// Autocorrelação normalizada de x[ini .. ini+tam) nos atrasos lagMin-1 .. lagMax+1.
// Devolve o atraso do pico escolhido (0 se não houver) e grava a correlação dele em rPico.
inline int picoAutocorrelacao(const float* x, int ini, int tam, int lagMin, int lagMax, float* r, float& rPico) {
  for (int L = lagMin - 1; L <= lagMax + 1; L++) {
    double sxy = 0, sxx = 0, syy = 0;
    for (int i = ini; i + L < ini + tam; i++) {
      sxy += (double)x[i] * x[i + L];
      sxx += (double)x[i] * x[i];
      syy += (double)x[i + L] * x[i + L];
    }
    r[L] = (sxx > 0 && syy > 0) ? (float)(sxy / sqrt(sxx * syy)) : 0.0f;
  }
  int melhor = -1;
  for (int L = lagMin; L <= lagMax; L++)
    if (r[L] > r[L - 1] && r[L] >= r[L + 1] && (melhor < 0 || r[L] > r[melhor])) melhor = L;
  if (melhor < 0) { rPico = 0; return 0; }
  // se a metade desse período também é um pico quase tão forte, o período verdadeiro é o menor
  for (int L = melhor / 2 - 1; L <= melhor / 2 + 1; L++)
    if (L >= lagMin && r[L] > r[L - 1] && r[L] >= r[L + 1] && r[L] >= 0.85f * r[melhor]) { melhor = L; break; }
  rPico = r[melhor];
  return melhor;
}

// ir: amostras IR contínuas; n: quantidade; fs: taxa efetiva em Hz (25 no VitalSinal).
// Devolve a FC em bpm (0 se não encontrar ritmo) e a qualidade do sinal de 0 a 100 (%),
// que é a correlação do sinal com ele mesmo deslocado de um batimento, no trecho mais limpo.
inline int estimarFC(const uint32_t* ir, int n, float fs, int& qualidade) {
  const int MAXN = 600;
  const int MAXLAG = 64;
  static float x[MAXN];
  static uint8_t cortado[MAXN];      // 1 = amostra limitada (provável movimento)
  qualidade = 0;
  if (n > MAXN) n = MAXN;

  // 1) tira a linha de base com média móvel de 1 s e inverte (o pulso vira pico)
  const int meia = (int)(fs / 2);
  int m = 0;
  for (int i = meia; i < n - meia; i++) {
    double s = 0;
    for (int k = -meia; k <= meia; k++) s += ir[i + k];
    x[m++] = -((float)ir[i] - (float)(s / (2 * meia + 1)));
  }
  // 2) suaviza com média móvel de 4 amostras
  for (int i = 0; i + 3 < m; i++) x[i] = (x[i] + x[i + 1] + x[i + 2] + x[i + 3]) / 4.0f;
  m -= 3;

  const int lagMin = (int)(fs * 60.0f / 180.0f);
  const int lagMax = (int)(fs * 60.0f / 35.0f);
  if (lagMin < 2 || lagMax + 1 >= MAXLAG || m < 2 * lagMax + 2) return 0;

  // 3) limita picos isolados (movimento, assentamento do dedo) a 3 desvios robustos,
  //    estimados pela mediana dos valores absolutos (histograma, sem ordenar o vetor)
  {
    float maxAbs = 0;
    for (int i = 0; i < m; i++) if (fabsf(x[i]) > maxAbs) maxAbs = fabsf(x[i]);
    if (maxAbs > 0) {
      const int B = 200;
      int hist[B] = {0};
      for (int i = 0; i < m; i++) {
        int b = (int)(fabsf(x[i]) / maxAbs * (B - 1));
        hist[b]++;
      }
      int acum = 0, b = 0;
      while (b < B && acum + hist[b] < m / 2) acum += hist[b++];
      float mediaAbs = (b + 0.5f) / (B - 1) * maxAbs;      // mediana de |x|
      float limite = 3.0f * 1.4826f * mediaAbs;
      for (int i = 0; i < m; i++) {
        cortado[i] = 0;
        if (limite <= 0) continue;
        if (x[i] > limite)  { x[i] = limite;  cortado[i] = 1; }
        if (x[i] < -limite) { x[i] = -limite; cortado[i] = 1; }
      }
    }
  }

  // 4) autocorrelação em trechos de 8 s, deslocados de 2 s em 2 s (o último termina no fim
  //    do sinal); fica o trecho mais limpo
  float r[MAXLAG];
  int tam = (int)(fs * 8);
  if (tam < 2 * lagMax + 2) tam = 2 * lagMax + 2;
  if (tam > m) tam = m;
  int passo = (int)(fs * 2);
  if (passo < 1) passo = 1;
  int melhorLag = 0, melhorIni = 0;
  float melhorR = -1;
  // primeiro só trechos com até 5% de amostras limitadas; se nenhum servir, aceita qualquer um
  for (int tolerancia = 0; tolerancia < 2 && melhorLag == 0; tolerancia++) {
    for (int ini = 0; ; ini += passo) {
      if (ini + tam > m) ini = m - tam;            // último trecho, alinhado ao fim
      int nCortados = 0;
      for (int i = ini; i < ini + tam; i++) nCortados += cortado[i];
      if (tolerancia == 1 || nCortados * 20 <= tam) {
        float rp;
        int lag = picoAutocorrelacao(x, ini, tam, lagMin, lagMax, r, rp);
        if (lag > 0 && rp > melhorR) { melhorR = rp; melhorLag = lag; melhorIni = ini; }
      }
      if (ini + tam >= m) break;
    }
  }
  if (melhorLag == 0) return 0;

  // 5) refina o período entre amostras (interpolação parabólica) no trecho escolhido
  float rp;
  picoAutocorrelacao(x, melhorIni, tam, lagMin, lagMax, r, rp);
  float a = r[melhorLag - 1], b = r[melhorLag], c = r[melhorLag + 1];
  float den = a - 2 * b + c;
  float desloc = (den != 0) ? 0.5f * (a - c) / den : 0.0f;
  if (desloc > 0.5f) desloc = 0.5f;
  if (desloc < -0.5f) desloc = -0.5f;
  float periodo = melhorLag + desloc;

  int q = (int)(b * 100.0f + 0.5f);
  qualidade = q < 0 ? 0 : (q > 100 ? 100 : q);
  return (int)(fs * 60.0f / periodo + 0.5f);
}
