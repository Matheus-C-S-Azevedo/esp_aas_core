# Testes unitários do esp_aas_core no computador (sem placa).
#
#   make            compila e roda os testes
#   make asan       idem, com AddressSanitizer + UndefinedBehaviorSanitizer
#   AAS_HOST_LOG=1 make   mostra o log da biblioteca
#
# Usa o Unity do ESP-IDF e o cJSON baixado pelo gerenciador de componentes.

IDF_PATH  ?= $(HOME)/.espressif/v6.0.2/esp-idf
CJSON_DIR ?= ../../../tcc_poc/firmware/managed_components/espressif__cjson/cJSON
UNITY_DIR := $(IDF_PATH)/components/unity/unity/src

# src/aas_model.c é compilado à parte, com a contagem de alocações (stubs/contagem_alocacao.h)
SRCS := main.c contagem_alocacao.c ../test_aas_model.c ../../src/aas_core.c \
        $(UNITY_DIR)/unity.c $(CJSON_DIR)/cJSON.c
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
          -Istubs -I../../include -I../../src -I$(UNITY_DIR) -I$(CJSON_DIR) \
          -DUNITY_INCLUDE_DOUBLE -DFIXTURE_DIR='"$(abspath ../fixtures)"' -DAAS_TESTE_CONTAGEM \
          -DEXEMPLOS_DIR='"$(abspath ../../examples)"'
OUT := build

.PHONY: test asan clean
test: $(OUT)/testes
	./$(OUT)/testes

asan: CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
asan: clean $(OUT)/testes
	./$(OUT)/testes

HEADERS := $(wildcard ../../include/*.h ../../src/*.h stubs/*.h stubs/*/*.h)

$(OUT)/aas_model.o: ../../src/aas_model.c $(HEADERS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -include stubs/contagem_alocacao.h -c $< -o $@

$(OUT)/testes: $(SRCS) $(OUT)/aas_model.o $(HEADERS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SRCS) $(OUT)/aas_model.o -o $@ -lpthread

clean:
	rm -rf $(OUT)
