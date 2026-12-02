#pragma once
#include <cstdlib>
#include <ctime>
extern "C" void* jpeg_test_malloc(size_t size);
extern "C" void jpeg_test_free(void* ptr);
#define malloc jpeg_test_malloc
#define free jpeg_test_free
