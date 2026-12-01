#include <stdint.h>
#include <testlib.h>
#include <device.user.h>
#include <mach.user.h>
#include <mach_port.user.h>

enum {
  SECTOR_SIZE = 512,
  WRITABLE_RECORDS = 256,
  READONLY_RECORDS = 128,
};

static const uint64_t large_records = (UINT64_C(1) << 32) + 512;
static const uint64_t large_slice_start = (UINT64_C(1) << 32) + 32;

static void check_slice(char *name, const char *suffix,
                        mach_port_t raw, uint64_t first,
                        char seed, char fill, vm_address_t buffer)
{
  enum { SLICE_RECORDS = 16 };
  char slice_name[8] = { name[0], name[1], name[2] };
  char missing[] = { name[0], name[1], name[2], 's', '4', '\0' };
  mach_port_t slice;
  dev_status_data_t status;
  mach_msg_type_number_t count = DEV_GET_RECORDS64_COUNT;
  io_buf_ptr_inband_t sample;
  io_buf_ptr_t read_buffer;
  int written;
  kern_return_t result;

  result = device_open(device_priv(), D_READ, missing, &slice);
  ASSERT(result == D_NO_SUCH_DEVICE, "empty partition aliases the raw disk");
  strcpy(slice_name + 3, suffix);
  result = device_open(device_priv(), D_READ | D_WRITE, slice_name, &slice);
  ASSERT_RET(result, "opening a VirtIO disk partition");
  result = device_get_status(slice, DEV_GET_RECORDS64, status, &count);
  ASSERT_RET(result, "getting partition geometry");
  ASSERT(count == DEV_GET_RECORDS64_COUNT &&
         status[DEV_GET_RECORDS64_RECORD_SIZE] == SECTOR_SIZE &&
         status[DEV_GET_RECORDS64_DEVICE_RECORDS_LO] == SLICE_RECORDS &&
         status[DEV_GET_RECORDS64_DEVICE_RECORDS_HI] == 0,
         "partition reports the raw disk geometry");

  count = sizeof(sample);
  result = device_read_inband(slice, 0, 0, 1, sample, &count);
  ASSERT_RET(result, "reading the first partition record");
  ASSERT(count == 1 && sample[0] == seed, "partition read has the wrong offset");
  result = device_read_inband(slice, 0, SLICE_RECORDS, 1, sample, &count);
  ASSERT(result == D_INVALID_RECNUM, "read outside a partition succeeds");

  memset((void *)buffer, fill, 2 * SECTOR_SIZE);
  result = device_write(slice, 0, SLICE_RECORDS - 1, (io_buf_ptr_t)buffer,
                        2 * SECTOR_SIZE, &written);
  ASSERT(result == D_INVALID_SIZE, "write across a partition boundary succeeds");
  result = device_write(slice, 0, SLICE_RECORDS - 1, (io_buf_ptr_t)buffer,
                        SECTOR_SIZE, &written);
  ASSERT_RET(result, "writing the last partition record");
  ASSERT(written == SECTOR_SIZE, "short write to a partition");

  result = device_read(slice, 0, SLICE_RECORDS - 1, 2 * SECTOR_SIZE,
                       &read_buffer, &count);
  ASSERT_RET(result, "reading the last partition record");
  ASSERT(count == SECTOR_SIZE && memcmp(read_buffer, (void *)buffer, count) == 0,
         "partition read is not clipped at the boundary");
  result = vm_deallocate(mach_task_self(), (vm_address_t)read_buffer, count);
  ASSERT_RET(result, "releasing a partition read buffer");

  result = device_read_inband(raw, 0, first + SLICE_RECORDS - 1, 1,
                              sample, &count);
  ASSERT_RET(result, "reading the partition write through the raw disk");
  ASSERT(count == 1 && sample[0] == fill, "partition write has the wrong offset");
  result = device_read_inband(raw, 0, first + SLICE_RECORDS, 1, sample, &count);
  ASSERT_RET(result, "reading the first record outside the partition");
  ASSERT(count == 1 && sample[0] == '\0', "partition write modified adjacent data");
  result = device_close(slice);
  ASSERT_RET(result, "closing a partition");
}

int main(int argc, char *argv[], int envc, char *envp[])
{
  char disk_names[][4] = { "vd0", "vd1", "vd2" };
  mach_port_t writable = MACH_PORT_NULL;
  mach_port_t large = MACH_PORT_NULL;
  char *writable_name = NULL;
  char *large_name = NULL;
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
      mach_msg_type_number_t status_count = DEV_GET_RECORDS64_COUNT;
      mach_port_t device;
      char *name = disk_names[disk];
      uint64_t records;

      result = device_open(device_priv(), D_READ, name, &device);
      ASSERT_RET(result, "opening a VirtIO block disk");
      result = device_get_status(device, DEV_GET_RECORDS64, status, &status_count);
      ASSERT_RET(result, "getting the 64-bit VirtIO disk geometry");
      ASSERT(status_count == DEV_GET_RECORDS64_COUNT, "wrong 64-bit geometry size");
      ASSERT(status[DEV_GET_RECORDS64_RECORD_SIZE] == SECTOR_SIZE,
             "wrong 64-bit geometry sector size");
      records = ((uint64_t)(uint32_t)status[DEV_GET_RECORDS64_DEVICE_RECORDS_HI] << 32)
                | (uint32_t)status[DEV_GET_RECORDS64_DEVICE_RECORDS_LO];

      status_count = DEV_GET_RECORDS_COUNT;
      result = device_get_status(device, DEV_GET_RECORDS, status, &status_count);
      ASSERT_RET(result, "getting the VirtIO disk geometry");
      ASSERT(status_count == DEV_GET_RECORDS_COUNT, "wrong geometry size");
      ASSERT(status[DEV_GET_RECORDS_RECORD_SIZE] == SECTOR_SIZE,
             "wrong sector size");
      ASSERT(status[DEV_GET_RECORDS_DEVICE_RECORDS] ==
             (records <= INT32_MAX ? records : 0), "wrong legacy record count");
      if (records == READONLY_RECORDS)
        {
          mach_port_t rejected;
          char damaged[] = { name[0], name[1], name[2], 's', '1', '\0' };

          result = device_set_status(device, DEV_FLUSH_CACHE, 0, 0);
          ASSERT(result == D_READ_ONLY, "flush of a read-only VirtIO disk");
          result = device_open(device_priv(), D_READ, damaged, &rejected);
          ASSERT(result == D_NO_SUCH_DEVICE, "GPT table with a bad CRC was accepted");
        }
      result = device_close(device);
      ASSERT_RET(result, "closing the VirtIO block disk");
      result = mach_port_deallocate(mach_task_self(), device);
      ASSERT_RET(result, "releasing the VirtIO block disk port");

      result = device_open(device_priv(), D_READ | D_WRITE, name, &device);
      if (records == READONLY_RECORDS)
        ASSERT(result == D_READ_ONLY, "write open of a read-only VirtIO disk");
      else if (records == large_records)
        {
          ASSERT(large == MACH_PORT_NULL, "extra large VirtIO disk");
          ASSERT_RET(result, "opening the large VirtIO disk");
          large = device;
          large_name = name;
        }
      else
        {
          ASSERT(records == WRITABLE_RECORDS, "wrong VirtIO block disk capacity");
          ASSERT(writable == MACH_PORT_NULL, "extra writable VirtIO disk");
          ASSERT_RET(result, "opening the writable VirtIO block disk");
          writable = device;
          writable_name = name;
        }
    }
  ASSERT(MACH_PORT_VALID(writable), "missing the writable VirtIO disk");
  ASSERT(MACH_PORT_VALID(large), "missing the large VirtIO disk");
  {
    mach_port_t rejected;
    char malformed[] = { writable_name[0], writable_name[1], writable_name[2],
                         's', '1', 'a', '\0' };
    char overlap[] = { writable_name[0], writable_name[1], writable_name[2],
                       's', '2', '\0' };

    result = device_open(device_priv(), D_READ, malformed, &rejected);
    ASSERT(result == D_NO_SUCH_DEVICE, "malformed partition name aliases a disk");
    result = device_open(device_priv(), D_READ, overlap, &rejected);
    ASSERT(result == D_NO_SUCH_DEVICE, "overlapping MBR partition was accepted");
    result = device_open(device_priv(), D_READ, "vd4294967296", &rejected);
    ASSERT(result == D_NO_SUCH_DEVICE, "wrapped disk number aliases a disk");
  }

  count = sizeof(sector_data);
  result = device_read_inband(writable, 0, WRITABLE_RECORDS, 1, sector_data,
                              &count);
  ASSERT(result == D_INVALID_RECNUM, "read beyond the end of the VirtIO disk");

  result = vm_allocate(mach_task_self(), &write_buffer, write_size, TRUE);
  ASSERT_RET(result, "allocating the VirtIO test buffer");
  check_slice(writable_name, "s1", writable, 8, 'M', 'm', write_buffer);
  check_slice(large_name, "s1", large, large_slice_start, 'G', 'g', write_buffer);
  check_slice(large_name, "s128", large, large_slice_start + 32, 'H', 'h',
              write_buffer);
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

  memset((void *)write_buffer, 'L', SECTOR_SIZE);
  result = device_write(large, 0, large_records - 34,
                        (io_buf_ptr_t)write_buffer, SECTOR_SIZE, &written);
  ASSERT_RET(result, "writing at a 64-bit VirtIO record number");
  ASSERT(written == SECTOR_SIZE, "short 64-bit VirtIO write");
  count = sizeof(sector_data);
  result = device_read_inband(large, 0, large_records - 34, 5, sector_data, &count);
  ASSERT_RET(result, "reading at a 64-bit VirtIO record number");
  ASSERT(count == 5 && memcmp(sector_data, "LLLLL", count) == 0,
         "wrong 64-bit VirtIO round-trip data");
  result = device_close(large);
  ASSERT_RET(result, "closing the large VirtIO disk");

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
