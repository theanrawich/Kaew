# Gateway OTA

The ESP32-S3 Gateway can receive a firmware image over Wi-Fi over a temporary Wi-Fi network created by the Gateway. A phone hotspot, router, and internet connection are unnecessary during the update. The sensor node continues to use USB flashing.

1. Keep the usual `firmware/include/gateway_wifi.h` for normal Cloud operation. Flash the first OTA-capable Gateway build over the Gateway's USB-to-UART port with `make gateway upload PORT=<serial-port>`. This also installs the partition table if the board does not already have it.
2. Build the next Gateway image with `make gateway`. The output is `firmware/.pio/build/gateway/firmware.bin`.
3. Run `make gateway monitor PORT=<serial-port>` at 115200 baud. Type `ota` and press Enter. The Gateway switches off the pump, leaves its normal Wi-Fi network, and prints the temporary `Kaew-OTA-…` network name, IP address, and one-time password. The pump stays locked until reboot. You have three minutes to connect and start uploading.
4. Connect your computer to `Kaew-OTA-…` using the password from the monitor. The Wi-Fi network has no internet access. Then run the following from the repository root and use the same password at the hidden prompt.

   ```sh
   printf 'Gateway IP: '
   read -r KAEW_OTA_IP
   printf 'One-time OTA password: '
   read -rs KAEW_OTA_PASSWORD
   printf '\n'
   python3 "${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-arduinoespressif32/tools/espota.py" \
     -i "$KAEW_OTA_IP" -p 3232 -a "$KAEW_OTA_PASSWORD" -r \
     -f firmware/.pio/build/gateway/firmware.bin
   unset KAEW_OTA_PASSWORD
   ```

5. The Gateway reboots after a successful upload. In the serial monitor, compare the `Firmware` line before and after. A new image has a different hash and boots from the other app partition. Verify that sensor readings resume and check the pump output during maintenance before using the pump again. If the upload fails, you can retry during the maintenance window. When the window expires, the Gateway turns off its temporary Wi-Fi. Restart the Gateway to restore normal operation or open a fresh OTA window.

The temporary Wi-Fi is password-protected. ArduinoOTA also authenticates the uploader with that password and checks the image checksum. This demo has no signed-image verification.
