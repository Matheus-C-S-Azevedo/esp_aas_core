# esp_aas_core

Componente ESP-IDF, escrito em C, para hospedar um **Asset Administration Shell (AAS)** diretamente
em microcontroladores ESP32 e expô-lo via **OPC UA**.

A aplicação descreve o ativo num modelo AAS V3 em JSON (o mesmo formato usado pelo AASX Package
Explorer e pelo Eclipse BaSyx). A biblioteca carrega esse modelo na memória, monta a partir dele um
servidor OPC UA ([open62541](https://www.open62541.org/), incluído) e oferece uma API para a
aplicação atualizar os valores em tempo de execução: um **AAS reativo (Tipo 2)** rodando no próprio
dispositivo.

Desenvolvido no Trabalho de Conclusão de Curso de Engenharia Eletrônica (EST/UEA, 2026), validado
com um medidor de energia ([tcc_poc](https://github.com/Matheus-C-S-Azevedo/tcc_poc)) e com o
exemplo [`sinaleiro`](examples/sinaleiro).

## Recursos

- Carrega modelos **AAS V3 (JSON)** de um texto na memória ou de um arquivo (ex.: cartão SD).
- **Servidor OPC UA gerado a partir do modelo:** cada Submodel, coleção e propriedade vira um nó.
  Os valores são lidos do modelo a cada requisição (*DataSource*), sem cópias periódicas.
- **API simples e segura entre tasks e núcleos:** endereçamento pelo caminho de idShorts
  (`"Status/Lamps/Red"`), tipagem estrita conforme o `valueType`, atualização atômica de várias
  propriedades com `aas_model_lock()`/`aas_model_unlock()`.
- **Escrita pelo cliente OPC UA, opcional e por propriedade:** a aplicação escolhe quais
  propriedades aceitam escrita (ex.: parâmetros de configuração); o servidor confere o tipo e uma
  função da aplicação pode validar o valor e é avisada da mudança, sem varredura periódica.
- **Pensado para pouca memória:** modelo e open62541 na PSRAM (opcional) e textos que reaproveitam
  o bloco em escritas periódicas (atualizar o modelo não aloca nem fragmenta o heap).
- **Carimbos de tempo corretos:** `SourceTimestamp` = horário da última escrita de cada propriedade;
  com o SNTP sincronizado, o relógio do servidor segue o relógio do sistema.
- **Métricas para avaliação:** contagem de elementos e bytes do modelo, folga mínima da pilha do
  servidor.

## Requisitos

- ESP-IDF **v6.0** ou superior.
- ESP32-S3 (testado no ESP32-S3-WROOM-1 N16R8) ou outro ESP32 com Wi-Fi. A PSRAM é recomendada,
  mas não obrigatória.
- Partição de aplicação de pelo menos ~1,2 MB (o open62541 é a maior parte do firmware). Ex.:
  `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE` com flash de 4 MB.

## Instalação

No `main/idf_component.yml` do projeto:

```yaml
dependencies:
  matheus-c-s-azevedo/esp_aas_core:
    git: https://github.com/Matheus-C-S-Azevedo/esp_aas_core.git
    version: v1.2.0
```

Ou, com uma cópia local do repositório:

```yaml
dependencies:
  matheus-c-s-azevedo/esp_aas_core:
    version: "*"
    override_path: "../caminho/para/esp_aas_core"
```

O cJSON vem do ESP Component Registry (`espressif/cjson`) e o open62541 já está incluído em
[`third_party/open62541`](third_party/open62541). Não há outras dependências.

## Uso

```c
#include "aas_core.h"

extern const char modelo_inicio[] asm("_binary_meu_ativo_aas_json_start");  // EMBED_TXTFILES
extern const char modelo_fim[]    asm("_binary_meu_ativo_aas_json_end");

// Chamada quando um cliente OPC UA escreve o fator (já gravado); != ESP_OK desfaz a escrita
static esp_err_t validar_fator(aas_prop_t *prop, void *ctx)
{
    double k;
    aas_prop_get_double(prop, &k);
    return (k > 0) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

void app_main(void)
{
    // 1. Modelo AAS a partir do JSON
    aas_model_t *model;
    ESP_ERROR_CHECK(aas_model_load_json(modelo_inicio, modelo_fim - modelo_inicio, &model));

    // 2. Configuração lida do próprio AAS (por caminho, uso ocasional)
    double fator;
    aas_get_double(model, "TechnicalData/Calibration/VoltageFactor", &fator);

    // 3. Handles resolvidos uma vez: no laço periódico não há busca de texto
    aas_prop_t *v = aas_prop_find(model, "OperationalData/Measurements/VoltageRMS");
    aas_prop_t *i = aas_prop_find(model, "OperationalData/Measurements/CurrentRMS");

    // 4. (Opcional) parâmetro que o cliente OPC UA pode alterar, validado pela aplicação
    aas_prop_set_writable(aas_prop_find(model, "TechnicalData/Calibration/VoltageFactor"),
                          true, validar_fator, NULL);

    // 5. Servidor OPC UA (depois de conectar ao Wi-Fi)
    aas_server_config_t cfg = AAS_SERVER_CONFIG_DEFAULT();
    cfg.endpoint_host = "192.168.0.42";          // IP da placa
    aas_server_t *server;
    ESP_ERROR_CHECK(aas_server_start(model, &cfg, &server));

    while (true) {
        aas_model_lock(model);                   // o cliente nunca vê V e I de instantes diferentes
        aas_prop_set_double(v, ler_tensao());
        aas_prop_set_double(i, ler_corrente());
        aas_model_unlock(model);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
```

A API completa, com a descrição de cada função e dos códigos de erro, está em
[`include/aas_core.h`](include/aas_core.h). Resumo:

| Grupo | Funções |
|---|---|
| Modelo | `aas_model_load_json`, `aas_model_load_file`, `aas_model_free`, `aas_model_get_stats` |
| Atualização atômica | `aas_model_lock`, `aas_model_unlock` |
| Por handle (laço periódico) | `aas_prop_find`, `aas_prop_type`, `aas_prop_set_{double,int,bool,string}`, `aas_prop_get_{double,int,bool,string}` |
| Escrita remota (OPC UA) | `aas_prop_set_writable`, `aas_prop_is_writable` |
| Por caminho (uso ocasional) | `aas_get_double`, `aas_set_double`, `aas_set_int`, `aas_set_string` |
| Servidor OPC UA | `aas_server_start`, `aas_server_stop`, `aas_server_stack_min_free` |

Os erros seguem o padrão `esp_err_t` do ESP-IDF: `ESP_ERR_NOT_FOUND` (caminho inexistente),
`ESP_ERR_INVALID_STATE` (tipo incompatível com o `valueType`), `ESP_ERR_INVALID_ARG` (valor fora da
faixa, ex.: `xs:int` acima de 32 bits), `ESP_ERR_NO_MEM`.

## Modelo AAS suportado

Subconjunto do metamodelo **AAS V3** (serialização JSON):

| Elemento | Suporte |
|---|---|
| `AssetAdministrationShell` | um por ambiente: `id`, `idShort`, `assetInformation` (`globalAssetId`, `assetKind`) |
| `Submodel` | `id`, `idShort`, `description` |
| `SubmodelElementCollection` | aninhamento até 16 níveis |
| `Property` | `valueType`: `xs:string`, `xs:boolean`, `xs:int`, `xs:long`, `xs:float`, `xs:double`, `xs:date` e `xs:dateTime` (as duas últimas como texto ISO 8601) |
| Outros elementos (ex.: `MultiLanguageProperty`, `Range`, `File`) | ignorados com um aviso no log e contados em `aas_model_stats_t.ignored`; a carga continua |

Validações na carga: JSON malformado, `idShort` repetido no mesmo nível e valor incompatível com o
`valueType` (ex.: `"abc"` em `xs:double`) retornam erro em vez de carregar um modelo inconsistente.

## Mapeamento AAS → OPC UA

| AAS | OPC UA |
|---|---|
| AAS, Submodel, SubmodelElementCollection | `Object` (`BaseObjectType`) |
| Property | `Variable` (`BaseDataVariableType`); somente leitura, ou leitura e escrita se marcada com `aas_prop_set_writable` |
| `id`, `globalAssetId`, `assetKind` | `Variable` (`PropertyType`) via `HasProperty` |
| `xs:boolean`, `xs:int`, `xs:long`, `xs:float`, `xs:double` | `Boolean`, `Int32`, `Int64`, `Float`, `Double` |
| `xs:dateTime` | `DateTime` |
| `xs:string`, `xs:date` | `String` |

- **Namespace:** o `id` da AAS (ex.: `urn:example:aas:traffic-light:001`).
- **NodeId:** string com o caminho de idShorts, o mesmo da API (`ns=2;s=Status/Lamps/Red`). É estável
  entre reinicializações e legível; os metadados usam `#` (`Nameplate#Id`), que não é válido em
  idShort e por isso nunca colide com uma propriedade.
- **Valores:** lidos do modelo a cada leitura do cliente, com `SourceTimestamp` da última escrita.
  Antes de o relógio ser sincronizado (horário anterior a 2020), o `SourceTimestamp` é omitido em
  vez de informar uma data errada.
- **Escrita:** só nas propriedades marcadas (`AccessLevel` = 3; as demais têm 1). O valor deve ser
  escalar e do tipo OPC UA exato da tabela acima (ex.: `Int32` para `xs:int`). Respostas:

  | Situação | StatusCode |
  |---|---|
  | Aceita | `Good` (o `SourceTimestamp` passa a ser o horário da escrita) |
  | Propriedade não marcada | `BadUserAccessDenied` |
  | Tipo diferente (ex.: `Double` ou `Int64` numa `xs:int`) | `BadTypeMismatch` |
  | Recusada pela função de validação da aplicação | `BadOutOfRange` (o valor anterior é mantido) |

O mapeamento segue a forma da especificação OPC UA para AAS, mas é simplificado: a especificação
completa exigiria o nodeset de tipos do AAS e o namespace 0 completo (o build usa o reduzido).

## Configuração

`idf.py menuconfig` → **esp_aas_core**:

| Opção | Padrão | Descrição |
|---|---|---|
| `AAS_CORE_MODEL_IN_PSRAM` | sim | Modelo e parser JSON na PSRAM |
| `AAS_CORE_OPCUA_IN_PSRAM` | sim | Memória do open62541 na PSRAM (libera ~110 KB de SRAM interna) |
| `AAS_CORE_MAX_PATH_LEN` | 128 | Tamanho máximo de um caminho de idShorts |

Servidor (`AAS_SERVER_CONFIG_DEFAULT()`): porta 4840, 4 sessões, pilha de 24 KB, prioridade 5,
núcleo 0. `endpoint_host` é obrigatório.

**Concorrência:** o modelo tem um mutex recursivo interno; todas as funções podem ser chamadas de
qualquer task ou núcleo. O open62541 é compilado sem multithreading e só a task do servidor o chama:
o mutex do modelo é o único ponto de contato entre a aplicação e o servidor.

## Exemplo: sinaleiro

[`examples/sinaleiro`](examples/sinaleiro) é o AAS de um semáforo: 3 submodelos (`Nameplate`,
`Configuration` com os tempos de cada luz e `Status` atualizado em tempo de execução). A luz atual
aparece no LED RGB endereçável da placa (WS2812; GPIO 48 no ESP32-S3-DevKitC-1 v1.0, configurável)
e, opcionalmente, em LEDs comuns.

```bash
cd examples/sinaleiro
idf.py set-target esp32s3
idf.py menuconfig        # Exemplo sinaleiro → SSID e senha do Wi-Fi (e GPIOs dos LEDs)
idf.py build flash monitor
```

Depois, conecte um cliente OPC UA (ex.: UaExpert) em `opc.tcp://<ip da placa>:4840` e acompanhe
`Status/CurrentLight` mudando. Os tempos (`Configuration/Timing/*Duration`, `Int32`, em segundos)
podem ser alterados de duas formas, sem mudar nenhuma linha de código:

- **Pelo cliente OPC UA, com o semáforo funcionando:** são as únicas propriedades graváveis do
  exemplo; o novo tempo vale a partir da próxima vez que a luz acender. Valores fora de 1 a 3600 s
  são recusados (`BadOutOfRange`).
- **No modelo:** abra `main/sinaleiro_aas.json` no AASX Package Explorer, altere e salve em JSON
  no mesmo arquivo, e recompile. O JSON do exemplo foi salvo assim pelo Package Explorer.

## Testes

Testes unitários com [Unity](https://github.com/ThrowTheSwitch/Unity), rodando no computador (sem
placa), com stubs do FreeRTOS e do ESP-IDF:

```bash
cd test/host
make          # compila e roda
make asan     # com AddressSanitizer + UndefinedBehaviorSanitizer
```

| # | Teste |
|---|---|
| 1–3 | Carga do modelo do medidor (contagens), valores iniciais, busca por caminho |
| 4–6 | Escrita e leitura por tipo, tipo incompatível recusado, `xs:int` fora da faixa |
| 7–8 | JSON inválido recusado, elemento fora do subconjunto ignorado e contado |
| 9 | Vazamento: 0 blocos remanescentes após 100 cargas (contagem exata de alocações) |
| 10 | Concorrência: leituras e escritas em threads diferentes, 0 inconsistências |
| 11 | Outro ativo (modelo do sinaleiro) e dois modelos simultâneos independentes |
| 12 | Permissão de escrita remota: desligada por padrão, habilitada por propriedade |

A escrita pelo OPC UA (nível de acesso, tipos, validação e efeito no ciclo do semáforo) foi
verificada na placa com um cliente [asyncua](https://github.com/FreeOpcUa/opcua-asyncio).

## Desempenho medido (ESP32-S3 N16R8, 240 MHz)

| | Medidor de energia | Sinaleiro |
|---|---|---|
| Modelo (Submodels / coleções / propriedades) | 3 / 5 / 39 | 3 / 2 / 14 |
| Memória do modelo (PSRAM) | 5 119 B | 2 213 B |
| Carga do JSON | 11,9 ms | — |
| Nós OPC UA criados | 54 em 86 ms | 26 em 50 ms |

No firmware do medidor, comparado ao mesmo servidor OPC UA sem AAS: **+0 KB de SRAM interna**,
+35 KB de PSRAM e +32,8 KB de flash; latência de leitura mediana de 13,3 ms (contra 12,8 ms) por
Wi-Fi; 14 h de operação contínua sem reinicialização e sem perda de memória (medições da v1.1;
o suporte à escrita da v1.2 acrescenta 8 B por elemento do modelo e menos de 1,1 KB de flash).

## Limitações

- Subconjunto do metamodelo (acima). Sem `ConceptDescription`; unidades podem ir na `description`.
- Escrita OPC UA apenas em propriedades escalares marcadas pela aplicação; sem métodos
  (`Operation`) nem eventos.
- Valores escritos pelo cliente ficam na RAM: ao reiniciar, voltam os do JSON. Para persistir,
  a aplicação pode salvá-los (ex.: NVS) no `on_write`.
- Sem segurança OPC UA (criptografia e autenticação desligadas no open62541): qualquer cliente na
  rede pode ler e, nas propriedades marcadas, escrever. Use só em rede confiável.
- Mapeamento OPC UA simplificado (não o nodeset completo da especificação).
- Um AAS por ambiente JSON.

## Estrutura

```
esp_aas_core/
├── include/aas_core.h       # API pública
├── src/                     # modelo (aas_model.c) e servidor OPC UA (aas_opcua.c)
├── third_party/open62541/   # open62541 v1.5.9 (amalgamação, MPL-2.0) + porte para o ESP-IDF
├── examples/sinaleiro/      # exemplo completo
├── test/                    # testes unitários (test/host: no computador)
├── Kconfig                  # opções do menuconfig
└── idf_component.yml        # manifesto do ESP Component Registry
```

## Licença

Este componente usa licença dupla:

- **Uso não comercial** (pessoal, acadêmico, pesquisa, ensino): gratuito, sob a [PolyForm Noncommercial 1.0.0](LICENSE).
- **Uso comercial**: exige licença comercial. Veja [COMMERCIAL_LICENSE.md](COMMERCIAL_LICENSE.md).

O open62541, em `third_party/open62541`, mantém a licença original
[MPL-2.0](third_party/open62541/LICENSE) e não foi modificado.

Copyright (c) 2026 Matheus C. S. Azevedo
