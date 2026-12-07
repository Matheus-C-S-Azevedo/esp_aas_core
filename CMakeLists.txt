# esp_aas_core: modelo AAS (JSON V3) + servidor OPC UA (open62541, incluído em third_party/)
set(OPEN62541_DIR "third_party/open62541")

set(srcs "src/aas_core.c"
         "src/aas_model.c"
         "src/aas_opcua.c"
         "${OPEN62541_DIR}/open62541.c")
if(CONFIG_AAS_CORE_OPCUA_IN_PSRAM)
    list(APPEND srcs "${OPEN62541_DIR}/port/ua_arch_esp.c")
endif()

idf_component_register(SRCS ${srcs}
                       # open62541.h é público: a aplicação pode usar a API do open62541 diretamente
                       INCLUDE_DIRS "include" "${OPEN62541_DIR}/include" "${OPEN62541_DIR}/port/include"
                       PRIV_INCLUDE_DIRS "src" "${OPEN62541_DIR}/port/freertos_compat"
                       REQUIRES esp_common lwip
                       PRIV_REQUIRES heap log freertos)

# Definições de plataforma do open62541 (ua_arch_esp.h) antes dos padrões dele. PUBLIC: todo código
# que inclui open62541.h precisa ver as mesmas definições.
target_compile_definitions(${COMPONENT_LIB} PUBLIC "UA_ARCH_HEADER=\"ua_arch_esp.h\"")

# Código de terceiros (MPL-2.0, não modificado): avisos não interrompem o build
set_source_files_properties("${OPEN62541_DIR}/open62541.c" PROPERTIES COMPILE_OPTIONS "-Wno-error;-w")
