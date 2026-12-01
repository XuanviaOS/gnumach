#include <testlib.h>
#include <device.user.h>
#include <mach.user.h>
#include <mach_port.user.h>

enum {
  SECTOR_SIZE = 512,
  WRITABLE_RECORDS = 256,
  READONLY_RECORDS = 128,
};

int main(int argc, char *argv[], int envc, char *envp[])
{
  char disk_names[][4] = { "vd0", "vd1" };
  mach_port_t writable = MACH_PORT_NULL;
  io_buf_ptr_inband_t sector_data;
  mach_msg_type_number_t count;
  io_buf_ptr_t read_buffer;
  vm_address_t write_buffer;
  const vm_size_t write_size = 3 * vm_page_size;
  const recnum_t start_record = WRITABLE_RECORDS - write_size / SECTOR_SIZE;
  int written;
  kern_return_t result;

  for (unsigned int disk = 0; disk < sizeof(disk_names) / sizeof(disk_names[0]);
       disk++)
    {
      dev_status_data_t status;
      mach_msg_type_number_t status_count = DEV_GET_RECORDS_COUNT;
      mach_port_t device;
      char *name = disk_names[disk];

      result = device_open(device_priv(), D_READ, name, &device);
      ASSERT_RET(result, "opening a VirtIO block disk");
      result = device_get_status(device, DEV_GET_RECORDS, status, &status_count);
      ASSERT_RET(result, "getting the VirtIO disk geometry");
      ASSERT(status_count == DEV_GET_RECORDS_COUNT, "wrong geometry size");
      ASSERT(status[DEV_GET_RECORDS_RECORD_SIZE] == SECTOR_SIZE,
             "wrong sector size");
      if (status[DEV_GET_RECORDS_DEVICE_RECORDS] == READONLY_RECORDS)
        {
          result = device_set_status(device, DEV_FLUSH_CACHE, 0, 0);
          ASSERT(result == D_READ_ONLY, "flush of a read-only VirtIO disk");
        }
      result = device_close(device);
      ASSERT_RET(result, "closing the VirtIO block disk");
      result = mach_port_deallocate(mach_task_self(), device);
      ASSERT_RET(result, "releasing the VirtIO block disk port");

      result = device_open(device_priv(), D_READ | D_WRITE, name, &device);
      if (status[DEV_GET_RECORDS_DEVICE_RECORDS] == READONLY_RECORDS)
        ASSERT(result == D_READ_ONLY, "write open of a read-only VirtIO disk");
      else
        {
          ASSERT(status[DEV_GET_RECORDS_DEVICE_RECORDS] == WRITABLE_RECORDS,
                 "wrong VirtIO block disk capacity");
          ASSERT(writable == MACH_PORT_NULL, "extra writable VirtIO disk");
          ASSERT_RET(result, "opening the writable VirtIO block disk");
          writable = device;
        }
    }
  ASSERT(MACH_PORT_VALID(writable), "missing the writable VirtIO disk");

  count = sizeof(sector_data);
  result = device_read_inband(writable, 0, WRITABLE_RECORDS, 1, sector_data,
                              &count);
  ASSERT(result == D_INVALID_RECNUM, "read beyond the end of the VirtIO disk");

  result = vm_allocate(mach_task_self(), &write_buffer, write_size, TRUE);
  ASSERT_RET(result, "allocating the VirtIO test buffer");
  memset((void *)write_buffer, 'F', write_size - SECTOR_SIZE);
  memset((void *)(write_buffer + write_size - SECTOR_SIZE), 'V', SECTOR_SIZE);

  result = device_write(writable, 0, start_record + 1,
                        (io_buf_ptr_t)write_buffer, write_size, &written);
  ASSERT(result == D_INVALID_SIZE, "write across the end of the VirtIO disk");
  result = device_write(writable, 0, start_record, (io_buf_ptr_t)write_buffer,
                        write_size - 1, &written);
  ASSERT(result == D_INVALID_SIZE, "unaligned write to the VirtIO disk");
  result = device_write(writable, 0, start_record, (io_buf_ptr_t)write_buffer,
                        write_size, &written);
  ASSERT_RET(result, "writing multiple pages to the VirtIO disk");
  ASSERT(written == write_size, "short VirtIO write");

  int flush_arg = 0;
  result = device_set_status(writable, DEV_GET_RECORDS, 0, 0);
  ASSERT(result == D_INVALID_OPERATION, "unsupported VirtIO set-status flavor");
  result = device_set_status(writable, DEV_FLUSH_CACHE, &flush_arg, 1);
  ASSERT(result == D_INVALID_SIZE, "unexpected VirtIO flush argument");
  result = device_set_status(writable, DEV_FLUSH_CACHE, 0, 0);
  ASSERT_RET(result, "flushing the writable VirtIO disk");

  result = device_read(writable, 0, start_record, write_size + SECTOR_SIZE,
                       &read_buffer, &count);
  ASSERT_RET(result, "reading multiple pages from the VirtIO disk");
  ASSERT(count == write_size, "wrong clipped VirtIO read size");
  ASSERT(memcmp(read_buffer, (void *)write_buffer, count) == 0,
         "wrong VirtIO round-trip data");
  result = vm_deallocate(mach_task_self(), (vm_address_t)read_buffer, count);
  ASSERT_RET(result, "releasing the VirtIO read buffer");
  result = vm_deallocate(mach_task_self(), write_buffer, write_size);
  ASSERT_RET(result, "releasing the VirtIO write buffer");

  count = sizeof(sector_data);
  result = device_read_inband(writable, 0, WRITABLE_RECORDS - 1, 5, sector_data,
                              &count);
  ASSERT_RET(result, "reading a partial VirtIO sector");
  ASSERT(count == 5 && memcmp(sector_data, "VVVVV", count) == 0,
         "wrong partial VirtIO sector");
  result = device_close(writable);
  ASSERT_RET(result, "closing the writable VirtIO disk");
  return 0;
}
