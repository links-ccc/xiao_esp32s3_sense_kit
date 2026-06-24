# XIAO ESP32S3 Sense Expansion Board Shield

Project-local shield for the Seeed XIAO Expansion Board when used with
`xiao_esp32s3_sense/esp32s3/procpu`.

The XIAO ESP32S3 Sense on-board microSD socket uses D2/GPIO3 as SPI CS. The
generic expansion board microSD socket also uses the XIAO D2 signal, so the two
sockets cannot be enabled on the same SPI bus at the same time without a
hardware change.

This project-local shield keeps the Sense on-board socket enabled as `/SD:` and
leaves the expansion board socket disabled by default.
