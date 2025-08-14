idf_component_register(
    SRCS "evaluacion2Sergio.c" "ssd1306.c" "dht11.c" "time_sync.c"  # Usar el mismo nombre de archivo principal
    INCLUDE_DIRS "include"  # Estandarizar la ruta
    #EMBED_TXTFILES "emqxsl_ca.pem" "server_root_cert.pem" "local_server_cert.pem"  # Todos los certificados necesarios
)