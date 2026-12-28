#ifndef AI_EARPHONES_H
#define AI_EARPHONES_H

enum {
    AI_EARPHONES_LEFT_BATTERY_DPID = 2,
    AI_EARPHONES_RIGHT_BATTERY_DPID = 3,
    AI_EARPHONES_CASE_BATTERY_DPID = 4,
    AI_EARPHONES_VOLUME_DPID = 5,
    AI_EARPHONES_SWITCH_DPID = 7,
    AI_EARPHONES_BT_STATUS_DPID = 33,
    AI_EARPHONES_BT_STATUS_CONNECTED = 2,
};

/* Firmware schema for the judaytxe BLE-only product. */
static const char AI_EARPHONES_SCHEMA[] =
    "["
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"interrupt\",\"drop\",\"off\"],\"type\":\"enum\"},\"id\":1,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":2,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":3,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":4,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":5,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"last\",\"next\"],\"type\":\"enum\"},\"id\":6,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":7,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"noise_cancellation\",\"transparency\",\"off\"],\"type\":\"enum\"},\"id\":8,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"commuting\",\"indoor\",\"outdoor\",\"noise_set\"],\"type\":\"enum\"},\"id\":9,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"transparency\",\"vocal\",\"trn_set\"],\"type\":\"enum\"},\"id\":10,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":11,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":12,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"mode_1\",\"mode_2\",\"mode_3\",\"mode_4\","
    "\"mode_5\",\"mode_6\",\"mode_7\",\"mode_8\"],\"type\":\"enum\"},\"id\":17,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"id\":18,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":19,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":20,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":21,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":22,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":23,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"down\",\"up\",\"next\",\"previous\",\"play\",\"ambient_sound\","
    "\"voice_assistant\"],\"type\":\"enum\"},\"id\":24,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":25,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"mode_1\",\"mode_2\"],\"type\":\"enum\"},\"id\":30,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":720,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":31,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"disconnect\",\"connecting\",\"connected\"],\"type\":\"enum\"},\"id\":33,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":42,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"id\":43,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":44,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":45,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":46,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"start\",\"end\"],\"type\":\"enum\"},\"id\":62,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"string\",\"maxlen\":255},\"id\":63,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"id\":65,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"id\":66,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"id\":86,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"id\":101,\"type\":\"raw\"}"
    "]";

#endif /* AI_EARPHONES_H */
