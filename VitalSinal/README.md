# VitalSinal — versão simplificada (ESP32 + MAX30102)

Projeto de Comunidade Integrada — Sistemas Embarcados — Unijorge 2026 — ODS 18.

> Protótipo educacional. Não é dispositivo médico e só deve ser usado com supervisão de profissional de enfermagem.

## Materiais (~R$ 68)

- ESP32 DevKit V1 + cabo USB de dados
- Módulo MAX30102
- 4 jumpers fêmea-fêmea
- Pote plástico reaproveitado como gabinete

A pressão e a temperatura são medidas com os aparelhos da enfermeira e digitadas no celular.

## Ligações

| MAX30102 | ESP32 |
| --- | --- |
| VIN | 3V3 |
| GND | GND |
| SDA | GPIO 21 |
| SCL | GPIO 22 |

## Arquivos

| Arquivo | Conteúdo |
| --- | --- |
| `VitalSinal.ino` | Firmware completo |
| `tipos.h` | Tipos `Nivel` e `Medicao` |
| `frequencia.h` | Cálculo da FC por autocorrelação (melhor trecho de 8 s) e qualidade do sinal |
| `diagram.json` | Circuito do Wokwi (modo simulação, 2 potenciômetros) |
| `libraries.txt` | Bibliotecas (nenhuma externa no modo simulação) |

## Simular no Wokwi

1. Crie um projeto ESP32 em wokwi.com e cole `VitalSinal.ino`, `tipos.h` e `diagram.json`.
   Antes de rodar, troque `#define MODO_SIMULACAO 0` para `1`.
2. Rode, ajuste os potenciômetros FC e SpO2 e digite `m` no monitor serial.
3. A classificação aparece no Serial.

## Gravar no hardware real

1. Arduino IDE → placa **ESP32 Dev Module** (pacote esp32 da Espressif).
2. Instale **SparkFun MAX3010x Pulse and Proximity Sensor Library**.
3. O código já vem com `#define MODO_SIMULACAO 0` (sensor real). Se quiser, troque `AP_SENHA`.
4. Grave. Duas piscadas do LED azul = pronto; piscadas lentas sem parar = sensor não encontrado
   (o aviso também aparece na página do celular).

## Uso em campo

1. Conecte o celular à rede `VitalSinal` (senha `triagem2026`) e abra `http://192.168.4.1`.
2. Preencha o formulário, incluindo PA e temperatura.
3. Toque em "Medir FC e SpO2 e salvar" e mantenha o dedo da pessoa no sensor por cerca de 20 s.
4. A página mostra se a triagem foi salva, o motivo de qualquer falha (com botão para medir de novo
   sem redigitar), o status do sensor e os últimos eventos. Não precisa de computador.
5. Ao fim do turno, baixe `triagens.csv` e `eventos.csv` e veja `/resumo`.
6. Antes do dia de campo, use "Apagar registros de teste" para começar com os arquivos limpos.

## Se a leitura falhar sempre

Toque em **Testar sinal do sensor (gráfico)** na página inicial. O teste mede 10 s, desenha o pulso
e mostra a qualidade, a luz refletida, a amplitude do pulso e a corrente do LED. Não salva nada.

Compilado sem erros no pacote esp32 2.0.9, nos dois modos.
