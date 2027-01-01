#pragma once
// Only FBInk's support for other Kobo models (sunxi) reads the accelerometer over i2c.
static inline int i2c_smbus_read_byte_data(int fd, unsigned char cmd) { (void)fd; (void)cmd; return -1; }
static inline int i2c_smbus_read_word_data(int fd, unsigned char cmd) { (void)fd; (void)cmd; return -1; }
