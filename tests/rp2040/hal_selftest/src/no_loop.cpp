/*
 * setup() and loop() are optional in a MySensors sketch. This gateway has neither and must still answer the version
 * request "0;0;3;0;2;" on UART0.
 */
#define MY_GATEWAY_SERIAL
#define MY_SERIALDEVICE Serial1

#include <MySensors.h>
