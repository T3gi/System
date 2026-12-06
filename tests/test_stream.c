/* App: base64 streaming (stream.c).  LR5: Console sends a strip one base64
 * line at a time with Stream_B64Encode; the lines must stay the same. */
#include <string.h>
#include "unity.h"
#include "stream.h"
#include "uart_capture.h"

void setUp(void) { uart_reset(); }
void tearDown(void) {}

static const char *enc(const char *s)
{
    static char out[64];
    uint32_t n = Stream_B64Encode((const uint8_t *)s, (uint32_t)strlen(s), out);
    out[n] = '\0';
    return out;
}

/* RFC 4648, section 10 */
static void test_rfc4648_vectors(void)
{
    TEST_ASSERT_EQUAL_STRING("",         enc(""));
    TEST_ASSERT_EQUAL_STRING("Zg==",     enc("f"));
    TEST_ASSERT_EQUAL_STRING("Zm8=",     enc("fo"));
    TEST_ASSERT_EQUAL_STRING("Zm9v",     enc("foo"));
    TEST_ASSERT_EQUAL_STRING("Zm9vYg==", enc("foob"));
    TEST_ASSERT_EQUAL_STRING("Zm9vYmE=", enc("fooba"));
    TEST_ASSERT_EQUAL_STRING("Zm9vYmFy", enc("foobar"));
}

/* 60 bytes: one line of 57 bytes, then a padded line of 3 bytes. */
static void test_send_b64_splits_lines_at_57_bytes(void)
{
    uint8_t in[60];
    for (unsigned i = 0; i < sizeof in; i++) in[i] = (uint8_t)i;
    ov7670_capture_stats_t st = { 1, 0, 60, 60, 0 };

    Stream_SendB64("STRIP", in, (int)sizeof in, 30, 0, 1, &st);

    char line1[80], line2[8];
    uint32_t n1 = Stream_B64Encode(in, 57, line1);
    line1[n1] = '\0';
    uint32_t n2 = Stream_B64Encode(in + 57, 3, line2);
    line2[n2] = '\0';

    const char *out = uart_out();
    TEST_ASSERT_NOT_NULL(strstr(out, "---STRIP-BEGIN w=30 start=0 lines=1 bytes=60 crc="));
    char expect[200];
    strcpy(expect, "---\r\n");
    strcat(expect, line1);
    strcat(expect, "\r\n");
    strcat(expect, line2);
    strcat(expect, "\r\n---STRIP-END---\r\n");
    TEST_ASSERT_NOT_NULL(strstr(out, expect));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rfc4648_vectors);
    RUN_TEST(test_send_b64_splits_lines_at_57_bytes);
    return UNITY_END();
}
