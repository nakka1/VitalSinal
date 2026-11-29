// Tipos do VitalSinal, em arquivo separado para que os protótipos que a
// Arduino IDE gera automaticamente já enxerguem Nivel e Medicao.
#pragma once

enum Nivel { VERDE = 0, AMARELO = 1, VERMELHO = 2 };

struct Medicao {
  bool  valida = false;
  int   fc = 0;
  int   spo2 = 0;
  float temp = 0.0;
  unsigned long uptime_s = 0;
  int qualidade = 0;        // qualidade do sinal de pulso, 0 a 100 (%)
  uint32_t irMedio = 0;     // nível médio de luz IR refletida (diagnóstico de pressão/saturação)
};
