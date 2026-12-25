#ifndef BLE_ONLY_CURTAIN_H
#define BLE_ONLY_CURTAIN_H

/* b9pa4ubn, schema 000002c84v (19 DPs, including read-only fault bitmap DP 12). */

static const char CURTAIN_INITIAL_STATE[] =
    "{\"dps\":{\"1\":\"stop\",\"109\":\"stop\"}}";

static const char CURTAIN_SCHEMA[] =
    "["
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"open\",\"stop\",\"close\",\"continue\"],\"type\":\"enum\"},\"id\":1,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":2,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":100,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":3,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"range\":[\"opening\",\"closing\",\"finish\"],\"type\":\"enum\"},\"id\":7,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":120000,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":10,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"maxlen\":3,\"type\":\"bitmap\"},\"id\":12,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":101,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"id\":102,\"type\":\"raw\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"left\",\"right\"],\"type\":\"enum\"},\"id\":103,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"none\",\"start\",\"end\",\"continue\"],\"type\":\"enum\"},\"id\":104,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":105,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":106,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":1440,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":107,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":108,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"range\":[\"left\",\"stop\",\"right\"],\"type\":\"enum\"},\"id\":109,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"range\":[\"full\",\"medial\",\"poor\"],\"type\":\"enum\"},\"id\":110,\"type\":\"obj\"},"
    "{\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":120000,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":111,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":112,\"type\":\"obj\"},"
    "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":600,\"scale\":0,\"step\":1,\"type\":\"value\"},\"id\":120,\"type\":\"obj\"}"
    "]";

#endif
