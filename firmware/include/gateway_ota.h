#pragma once

void logGatewayFirmware();

// Returns true after entering maintenance, until the Gateway reboots.
bool serviceGatewayOta();
