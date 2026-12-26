/**
 * @author Sean Hobeck
 * @date 2026-12-26
 */
#include "def.h"
#include <fcntl.h>
#include <unistd.h>

test_noinline int
target_function_1() {
   int fd = open("log/tmp2.log", O_RDWR | O_CREAT, 0644);
   if (fd < 0) return -1;
   ssize_t written = write(fd, "hello there!!!!", 15u);
   if (written < 0) return -2;
   char buffer[256];
   ssize_t bytes = read(fd, buffer, 128);
   if (bytes < 0) return -3;
   int retval = close(fd);
   if (retval < 0) return -4;
   return 0;
};

/** a condition to return a failure. */
tapi_condition(nix_action_fail, ...) {
    return E_TAPI_CONDITION_FAIL;
}

/** we create one test for success, and one for failure. */
#define TEST_DEFINITIONS(function, failure_retval) \
    tapi_test(test_##function) { \
        /* arrange & act. */ \
        int retval = target_function_1(); \
        /* assert. */ \
        tapi_assert(retval == 0); \
        return E_TAPI_TEST_RESULT_PASSED; \
    } \
    \
    tapi_test(test_##function##_failure) { \
        /* arrange & act. */ \
        int retval = target_function_1(); \
        /* assert. */ \
        tapi_assert(retval == failure_retval); \
        return E_TAPI_TEST_RESULT_PASSED; \
    }

/** we declare each test like defined above. */
#define TEST_DECLARATIONS(function, failure_retval) \
    tapi_add_test_and_auto_mock(context, "test_" #function, \
            test_##function, target_function_1, #function, 0x0, 0x0, false); \
    tapi_add_test_and_auto_mock(context, "test_" #function "_failure", \
            test_##function##_failure, target_function_1, #function, 0x0, nix_action_fail, false);

/** apply a macro to each of the NIX methods tested here. */
#define NIX_TESTS(M) \
    M(open, -1) \
    M(write, -2) \
    M(read, -3) \
    M(close, -4) \

/** define all tests. */
NIX_TESTS(TEST_DEFINITIONS)

int main(void) {
    tapi_context_t* context = tapi_init();
    NIX_TESTS(TEST_DECLARATIONS)
    tapi_run_context(context);
    return 0;
}
