# XIAO ESP32S3 Sense Expansion Board Shield

Project-local shield for the Seeed XIAO Expansion Board when used with
`xiao_esp32s3_sense/esp32s3/procpu`.

The upstream generic shield maps the expansion board microSD socket to SPI CS0.
The XIAO ESP32S3 Sense already uses SPI CS0 for its on-board microSD socket, so
this shield keeps the on-board socket at CS0 and maps the expansion board socket
to CS1.
