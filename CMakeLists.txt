idf_component_register(SRCS "src/aas_core.c"
                            "src/aas_model.c"
                            "src/aas_opcua.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES esp_common
                       PRIV_REQUIRES heap log freertos open62541)
