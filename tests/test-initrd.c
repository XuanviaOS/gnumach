#include <testlib.h>
#include <device.user.h>
#include <mach.user.h>

int main(int argc, char *argv[], int envc, char *envp[])
{
  static const char expected[] = "Mach initrd ramdisk\n";
  io_buf_ptr_inband_t data;
  mach_msg_type_number_t count = sizeof(data);
  dev_status_data_t status;
  mach_msg_type_number_t status_count = DEV_GET_RECORDS_COUNT;
  mach_port_t device;
  kern_return_t result;
  recnum_t last_record;
  vm_address_t write_buffer;
  vm_size_t write_size = vm_page_size * 3;
  io_buf_ptr_t read_buffer;
  int written;

  ASSERT(argc == 4, "missing the bootstrap ramdisk name");
  result = device_open(device_priv(), D_READ | D_WRITE, argv[3], &device);
  ASSERT_RET(result, "opening the bootstrap ramdisk");
  result = device_read_inband(device, 0, 0, sizeof(expected) - 1, data, &count);
  ASSERT_RET(result, "reading the bootstrap ramdisk");
  ASSERT(count == sizeof(expected) - 1, "unexpected bootstrap ramdisk read size");
  ASSERT(memcmp(data, expected, count) == 0, "unexpected bootstrap ramdisk data");
  result = device_get_status(device, DEV_GET_RECORDS, status, &status_count);
  ASSERT_RET(result, "getting the ramdisk geometry");
  ASSERT(status_count == DEV_GET_RECORDS_COUNT, "unexpected ramdisk status size");
  ASSERT(status[DEV_GET_RECORDS_RECORD_SIZE] == 512, "unexpected record size");
  ASSERT(status[DEV_GET_RECORDS_DEVICE_RECORDS] > 1, "missing ramdisk records");
  last_record = status[DEV_GET_RECORDS_DEVICE_RECORDS] - 1;

  status_count = DEV_GET_RECORDS64_COUNT;
  result = device_get_status(device, DEV_GET_RECORDS64, status, &status_count);
  ASSERT_RET(result, "getting the 64-bit ramdisk geometry");
  ASSERT(status_count == DEV_GET_RECORDS64_COUNT, "unexpected 64-bit ramdisk status size");
  ASSERT(status[DEV_GET_RECORDS64_RECORD_SIZE] == 512, "unexpected 64-bit record size");
  ASSERT(status[DEV_GET_RECORDS64_DEVICE_RECORDS_LO] == last_record + 1 &&
         status[DEV_GET_RECORDS64_DEVICE_RECORDS_HI] == 0, "wrong 64-bit ramdisk record count");

  result = device_read_inband(device, 0, (UINT64_MAX / 512) + 1, 1, data, &count);
  ASSERT(result == D_INVALID_RECNUM, "ramdisk record number wraps around");

  result = vm_allocate(mach_task_self(), &write_buffer, write_size, TRUE);
  ASSERT_RET(result, "allocating a ramdisk write buffer");
  memset((void *) write_buffer, 'R', write_size);
  result = device_write(device, 0, last_record, (io_buf_ptr_t) write_buffer,
                        write_size, &written);
  ASSERT_RET(result, "writing across the end of the ramdisk");
  ASSERT(written == 512, "unexpected clipped ramdisk write size");
  result = vm_deallocate(mach_task_self(), write_buffer, write_size);
  ASSERT_RET(result, "releasing the ramdisk write buffer");

  result = device_read(device, 0, last_record, write_size, &read_buffer, &count);
  ASSERT_RET(result, "reading across the end of the ramdisk");
  ASSERT(count == 512, "unexpected clipped ramdisk read size");
  for (mach_msg_type_number_t index = 0; index < count; index++)
    ASSERT(read_buffer[index] == 'R', "unexpected clipped ramdisk data");
  result = vm_deallocate(mach_task_self(), (vm_address_t) read_buffer, count);
  ASSERT_RET(result, "releasing the ramdisk read buffer");

  result = device_close(device);
  ASSERT_RET(result, "closing the bootstrap ramdisk");
  result = device_open(device_priv(), D_READ | D_WRITE, "console", &device);
  ASSERT_RET(result, "opening the console");
  {
    static char message[] = "Mach initrd console write\r\n";
    result = device_write_inband(device, 0, 0, message, sizeof(message) - 1,
                                 &written);
    ASSERT_RET(result, "writing to the console");
    ASSERT(written == sizeof(message) - 1, "short console write");
  }
  {
    io_buf_ptr_t input;

    result = device_read(device, 0, 0, 1, &input, &count);
    ASSERT_RET(result, "reading from the console");
    ASSERT(count == 1 && input[0] == 'X', "unexpected console input");
    result = vm_deallocate(mach_task_self(), (vm_address_t)input, count);
    ASSERT_RET(result, "releasing the console input buffer");
  }
  result = device_close(device);
  ASSERT_RET(result, "closing the console");
  return 0;
}
