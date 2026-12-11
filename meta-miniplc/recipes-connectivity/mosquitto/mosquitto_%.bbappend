# mosquitto-native is only the broker for the MQTT tests on the PC (design 03).
# It does not need WebSockets, and libwebsockets-native 4.2.2 does not compile
# with newer host compilers (-Werror on const / enum mismatches). The target
# package for the Pi is unchanged.
PACKAGECONFIG:remove:class-native = "websockets"
