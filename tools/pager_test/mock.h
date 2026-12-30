#include <stdint.h>
void mock_init(void); void mock_fail_on(void); int mock_page_ok(uint32_t a); uint32_t mock_pages(void);
extern uint32_t g_mock_low, g_mock_bad_protect, g_mock_fails;
