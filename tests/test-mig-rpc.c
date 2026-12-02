#include <testlib.h>
#include <mach.user.h>
#include <mach_port.user.h>
#include <test-mig-rpc.user.h>
#include <test-mig-rpc.server.h>

extern boolean_t test_mig_rpc_server (mach_msg_header_t *, mach_msg_header_t *);

kern_return_t
server_transform (mach_port_t port, uint64_t value, uint64_t *result)
{
  ASSERT (MACH_PORT_VALID (port), "server did not receive a valid port");
  if (!value)
    return KERN_INVALID_ARGUMENT;

  *result = value ^ UINT64_C (0xfedcba9876543210);
  return KERN_SUCCESS;
}

static void
serve (void *argument)
{
  mach_port_t port = *(mach_port_t *) argument;
  ASSERT_RET (mach_msg_server_once (test_mig_rpc_server, 256, port, 0),
              "serve successful RPC");
  ASSERT_RET (mach_msg_server_once (test_mig_rpc_server, 256, port, 0),
              "serve failing RPC");
  thread_terminate (mach_thread_self ());
}

int
main (int argc, char *argv[], int envc, char *envp[])
{
  task_t task = mach_task_self ();
  mach_port_t port;
  uint64_t value = UINT64_C (0x0123456789abcdef);
  uint64_t result = 0;

  ASSERT_RET (mach_port_allocate (task, MACH_PORT_RIGHT_RECEIVE, &port),
              "allocate server port");
  ASSERT_RET (mach_port_insert_right (task, port, port, MACH_MSG_TYPE_MAKE_SEND),
              "create send right");
  thread_t server = test_thread_start (task, serve, &port);

  ASSERT_RET (transform (port, value, &result), "call generated client stub");
  ASSERT (result == UINT64_MAX, "round-trip changed the 64-bit result");
  ASSERT (transform (port, 0, &result) == KERN_INVALID_ARGUMENT,
          "generated client did not receive the server error");
  ASSERT (result == UINT64_MAX, "failed RPC changed the output argument");

  wait_thread_terminated (server);
  ASSERT_RET (mach_port_deallocate (task, server), "deallocate server thread port");
  ASSERT_RET (mach_port_destroy (task, port), "destroy server port");
  return 0;
}
