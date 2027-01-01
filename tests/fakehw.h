// Force-included when building the fake-hardware test: sends device access to files under $FAKE_ROOT.
#pragma once
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>
int fake_open(const char *p, int fl, ...);
FILE *fake_fopen(const char *p, const char *m);
int fake_access(const char *p, int m);
int fake_ioctl(int fd, unsigned long req, ...);
int fake_settimeofday(const void *tv, const void *tz);
int fake_system(const char *cmd);
#ifndef FAKEHW_IMPL
#define open fake_open
#define fopen fake_fopen
#define access fake_access
#define ioctl fake_ioctl
#define settimeofday fake_settimeofday
#define system fake_system
#endif
