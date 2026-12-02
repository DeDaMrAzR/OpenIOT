#include "../hal_ota.h"

#include "../../new_common.h"
#include "../../new_cfg.h"
#include "typedef.h"
#include "flash_pub.h"
//#include "flash.h"
#include "../../logging/logging.h"
#include "../../httpclient/http_client.h"
#include "../../httpserver/new_http.h"
#include "../../driver/drv_public.h"
#include "../../driver/drv_bl_shared.h"

static unsigned char *sector = (void *)0;
int sectorlen = 0;
unsigned int addr = 0xff000;
#define SECTOR_SIZE 0x1000
static void store_sector(unsigned int addr, unsigned char *data);
extern void flash_protection_op(UINT8 mode,PROTECT_TYPE type);

// from wlan_ui.c
void bk_reboot(void);

// from flash.c
extern UINT32 flash_read(char *user_buf, UINT32 count, UINT32 address);
extern UINT32 flash_write(char *user_buf, UINT32 count, UINT32 address);
extern UINT32 flash_ctrl(UINT32 cmd, void *parm);

int HAL_FlashRead(char*buffer, int readlen, int startaddr) {
	int res;
	res = flash_read((char*)buffer, readlen, startaddr);
	return res;
}

int init_ota(unsigned int startaddr){
    flash_init();
	  flash_protection_op(FLASH_XTX_16M_SR_WRITE_ENABLE, FLASH_PROTECT_NONE);
    if (startaddr > 0xff000){
        if (sector){
            addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"aborting OTS, sector already non-null");
            return 0;
        }
        sector = os_malloc(SECTOR_SIZE);
        sectorlen = 0;
        addr = startaddr;
        addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"init OTA, startaddr 0x%x", startaddr);
        return 1;
    }
    addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"aborting OTA, startaddr 0x%x < 0xff000", startaddr);
    return 0;
}

void close_ota(){
    addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"");
    if (sectorlen){
        addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"close OTA, additional 0x%x FF added", SECTOR_SIZE - sectorlen);
        memset(sector+sectorlen, 0xff, SECTOR_SIZE - sectorlen);
        sectorlen = SECTOR_SIZE;
        store_sector(addr, sector);
        addr += 1024;
        sectorlen = 0;
    }
    addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"close OTA, addr 0x%x", addr);

    os_free(sector);
    sector = (void *)0;
	  flash_protection_op(FLASH_XTX_16M_SR_WRITE_ENABLE, FLASH_UNPROTECT_LAST_BLOCK);
}

void add_otadata(unsigned char *data, int len)
{
    if (!sector) return;
    //addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"OTA DataRxed start: %02.2x %02.2x len %d", data[0], data[1], len);
    while (len > 0)
    {
        // force it to sleep...  we MUST have some idle task processing
	    // else task memory doesn't get freed

        if (sectorlen < SECTOR_SIZE)
        {
            int lenstore = SECTOR_SIZE - sectorlen;
            if (lenstore > len) 
                lenstore = len;
            memcpy(sector + sectorlen, data, lenstore);
            data += lenstore;
            len -= lenstore;
            sectorlen += lenstore;
            //addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"OTA sector start: %02.2x %02.2x len %d", sector[0], sector[1], sectorlen);
        }

        if (sectorlen == SECTOR_SIZE){
            store_sector(addr, sector);
            addr += SECTOR_SIZE;
            sectorlen = 0;
        } else {
            //addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"OTA sectorlen 0x%x not yet 0x%x", sectorlen, SECTOR_SIZE);
            rtos_delay_milliseconds(10);
        }
    }
}

static void store_sector(unsigned int addr, unsigned char *data){
    //if (!(addr % 0x4000))
    {
      addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"%x", addr);
    }
    //addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"writing OTA, addr 0x%x", addr);
    flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0);
    flash_ctrl(CMD_FLASH_ERASE_SECTOR, &addr);
    flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0);
    flash_write((char *)data , SECTOR_SIZE, addr);
    OTA_IncrementProgress(SECTOR_SIZE);
}


#if PLATFORM_BK7231N
static struct {
	unsigned char *buffer;
	unsigned int address, end, received, expected, buffered;
	unsigned int payload_crc, expected_crc;
	int stage, header_valid;
} n_ota;

static unsigned int n_ota_le32(const unsigned char *p) {
	return (unsigned int)p[0] | (unsigned int)p[1] << 8 |
		(unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static unsigned int n_ota_crc32(unsigned int crc, const unsigned char *data, unsigned int length) {
	unsigned int i;
	crc = ~crc;
	while (length--) {
		crc ^= *data++;
		for (i = 0; i < 8; i++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

static int n_ota_store(unsigned int address, const unsigned char *data) {
	unsigned char check[32];
	unsigned int offset;
	if ((address & (SECTOR_SIZE - 1)) || address > n_ota.end - SECTOR_SIZE ||
		flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0) != 0 ||
		flash_ctrl(CMD_FLASH_ERASE_SECTOR, &address) != 0 ||
		flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0) != 0 ||
		flash_write((char *)data, SECTOR_SIZE, address) != 0) {
		return 0;
	}
	for (offset = 0; offset < SECTOR_SIZE; offset += sizeof(check)) {
		if (flash_read((char *)check, sizeof(check), address + offset) != 0 ||
			memcmp(check, data + offset, sizeof(check))) {
			return 0;
		}
	}
	OTA_IncrementProgress(SECTOR_SIZE);
	return 1;
}

static void n_ota_release(int success) {
	if (n_ota.buffer) {
		if (!success && n_ota.stage) {
			unsigned int start = START_ADR_OF_BK_PARTITION_OTA;
			flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0);
			if (flash_ctrl(CMD_FLASH_ERASE_SECTOR, &start) != 0) {
				ADDLOG_ERROR(LOG_FEATURE_OTA, "Failed to invalidate OTA staging header");
			}
		}
		os_free(n_ota.buffer);
		memset(&n_ota, 0, sizeof(n_ota));
		flash_protection_op(FLASH_XTX_16M_SR_WRITE_ENABLE, FLASH_UNPROTECT_LAST_BLOCK);
	}
	OTA_ResetProgress();
}

static int n_ota_begin(unsigned int start, unsigned int end, unsigned int length) {
	unsigned int first = START_ADR_OF_BK_PARTITION_OTA;
	if (n_ota.buffer || start <= 0xFF000u || start >= end ||
		(start & (SECTOR_SIZE - 1)) || (end & (SECTOR_SIZE - 1)) ||
		end > 0x200000u || length > end - start) {
		return 0;
	}
	if (start == first && end > BK7231N_OTA_END) {
		end = BK7231N_OTA_END;
	}
	if (length > end - start) {
		return 0;
	}
	memset(&n_ota, 0, sizeof(n_ota));
	n_ota.buffer = os_malloc(2 * SECTOR_SIZE);
	if (!n_ota.buffer) {
		return 0;
	}
	memset(n_ota.buffer, 0xFF, 2 * SECTOR_SIZE);
	n_ota.address = start;
	n_ota.end = end;
	n_ota.expected = length;
	n_ota.stage = start == first;
	flash_init();
	flash_protection_op(FLASH_XTX_16M_SR_WRITE_ENABLE, FLASH_PROTECT_NONE);
	if (n_ota.stage && (flash_ctrl(CMD_FLASH_WRITE_ENABLE, (void *)0) != 0 ||
		flash_ctrl(CMD_FLASH_ERASE_SECTOR, &first) != 0)) {
		n_ota_release(0);
		return 0;
	}
	return 1;
}

static int n_ota_header(void) {
	const unsigned char *header = n_ota.buffer;
	unsigned int raw = n_ota_le32(header + 84), packed = n_ota_le32(header + 88);
	unsigned int algo = n_ota_le32(header + 4), total;
	if (memcmp(header, "RBL", 4) || memcmp(header + 12, "app", 4) ||
		(algo != 0 && algo != 2 && algo != 0x100 && algo != 0x102) ||
		n_ota_crc32(0, header, 92) != n_ota_le32(header + 92) ||
		raw < 32 || raw > BK7231N_LFS_START - BK7231N_APP_PHYSICAL_START ||
		((raw + 31u) / 32u) * 34u > BK7231N_LFS_START - BK7231N_APP_PHYSICAL_START ||
		packed == 0 || packed > BK7231N_OTA_END - START_ADR_OF_BK_PARTITION_OTA - 96u) {
		ADDLOG_ERROR(LOG_FEATURE_OTA, "Rejected RBL header, app size, or layout");
		return 0;
	}
	total = packed + 96u;
	if ((n_ota.expected && n_ota.expected != total) || n_ota.received > total) {
		return 0;
	}
	n_ota.expected = total;
	n_ota.expected_crc = n_ota_le32(header + 76);
	n_ota.header_valid = 1;
	ADDLOG_INFO(LOG_FEATURE_OTA, "RBL app=%u package=%u LFS=0x%X-0x%X", raw, total,
		BK7231N_LFS_START, BK7231N_LFS_END);
	return 1;
}

static int n_ota_flush(void) {
	if (n_ota.stage && n_ota.address == START_ADR_OF_BK_PARTITION_OTA) {
		memcpy(n_ota.buffer + SECTOR_SIZE, n_ota.buffer, SECTOR_SIZE);
	} else if (!n_ota_store(n_ota.address, n_ota.buffer)) {
		return 0;
	}
	n_ota.address += SECTOR_SIZE;
	n_ota.buffered = 0;
	memset(n_ota.buffer, 0xFF, SECTOR_SIZE);
	return 1;
}

static int n_ota_feed(const unsigned char *data, unsigned int length) {
	if (!n_ota.buffer || length > n_ota.end - n_ota.address - n_ota.buffered ||
		(n_ota.expected && length > n_ota.expected - n_ota.received)) {
		return 0;
	}
	while (length) {
		unsigned int count = SECTOR_SIZE - n_ota.buffered;
		if (n_ota.expected && length > n_ota.expected - n_ota.received) {
			return 0;
		}
		unsigned int skip = n_ota.received < 96 ? 96 - n_ota.received : 0;
		if (count > length) {
			count = length;
		}
		memcpy(n_ota.buffer + n_ota.buffered, data, count);
		if (n_ota.stage && count > skip) {
			n_ota.payload_crc = n_ota_crc32(n_ota.payload_crc, data + skip, count - skip);
		}
		n_ota.buffered += count;
		n_ota.received += count;
		OTA_SetTotalBytes(n_ota.received);
		if (n_ota.stage && !n_ota.header_valid && n_ota.received >= 96 && !n_ota_header()) {
			return 0;
		}
		if (n_ota.buffered == SECTOR_SIZE && !n_ota_flush()) {
			return 0;
		}
		data += count;
		length -= count;
	}
	return 1;
}

static int n_ota_finish(void) {
	int success = n_ota.buffer && n_ota.received == n_ota.expected &&
		(!n_ota.stage || (n_ota.header_valid && n_ota.payload_crc == n_ota.expected_crc));
	if (success && n_ota.buffered) {
		success = n_ota_flush();
	}
	if (success && n_ota.stage) {
		success = n_ota_store(START_ADR_OF_BK_PARTITION_OTA, n_ota.buffer + SECTOR_SIZE);
	}
	ADDLOG_INFO(LOG_FEATURE_OTA, "Flash transfer %s, received=%u expected=%u",
		success ? "complete" : "rejected", n_ota.received, n_ota.expected);
	n_ota_release(success);
	return success;
}

static int n_ota_post(http_request_t *request, int startaddr, int maxaddr) {
	int remaining = request->contentLength, received = request->bodylen;
	const unsigned char *data = (const unsigned char *)request->bodystart;
	int total = remaining;
	if (remaining <= 0 || received < 0 || received > remaining || startaddr < 0 || maxaddr < 0 ||
		!n_ota_begin((unsigned int)startaddr, (unsigned int)maxaddr, (unsigned int)remaining)) {
		return http_rest_error(request, 400, "Invalid flash transfer length or active transfer");
	}
	if (!received) {
		received = recv(request->fd, request->received, request->receivedLenmax, 0);
		data = (const unsigned char *)request->received;
	}
	while (remaining) {
		if (received <= 0 || received > remaining || !n_ota_feed(data, (unsigned int)received)) {
			n_ota_release(0);
			return http_rest_error(request, 400, "RBL/layout validation or flash transfer failed");
		}
		remaining -= received;
		if (remaining) {
			received = recv(request->fd, request->received, request->receivedLenmax, 0);
			data = (const unsigned char *)request->received;
		}
	}
	if (!n_ota_finish()) {
		return http_rest_error(request, 400, "Incomplete or corrupt flash transfer");
	}
	if (startaddr == START_ADR_OF_BK_PARTITION_OTA) {
		CFG_IncrementOTACount();
		CFG_Save_IfThereArePendingChanges();
	}
	http_setup(request, httpMimeTypeJson);
	hprintf255(request, "{\"size\":%d}", total);
	poststr(request, NULL);
	return 0;
}
#endif

httprequest_t httprequest;

int myhttpclientcallback(httprequest_t* request){

  //httpclient_t *client = &request->client;
  httpclient_data_t *client_data = &request->client_data;

  // NOTE: Called from the client thread, beware
  //It is not clear if we can just update total_bytes instead of incrementing. Maintaining previous behavior.
#if PLATFORM_BK7231N
	static int pull_active;
	if (request->state == 0) {
		pull_active = n_ota_begin(START_ADR_OF_BK_PARTITION_OTA, BK7231N_OTA_END, 0);
		return pull_active ? 0 : 1;
	}
	if (!pull_active) {
		return 1;
	}
	if (request->state < 0 || (request->state == 1 &&
		((request->client_data.response_content_len >= 0 &&
		(unsigned int)request->client_data.response_content_len > BK7231N_OTA_END - START_ADR_OF_BK_PARTITION_OTA) ||
		!n_ota_feed((const unsigned char *)request->client_data.response_buf,
		(unsigned int)request->client_data.response_buf_filled)))) {
		n_ota_release(0);
		pull_active = 0;
		return 1;
	}
	if (request->state != 2) {
		return 0;
	}
	pull_active = 0;
	if (!n_ota_finish()) {
		return 1;
	}
#endif
  OTA_SetTotalBytes(OTA_GetTotalBytes() + request->client_data.response_buf_filled);

  switch(request->state){
    case 0: // start
      //init_ota(0xff000);

#if !PLATFORM_BK7231N
      init_ota(START_ADR_OF_BK_PARTITION_OTA);
#endif
      addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"\rmyhttpclientcallback state %d total %d/%d", request->state, OTA_GetTotalBytes(), request->client_data.response_content_len);
      break;
    case 1: // data
      if (request->client_data.response_buf_filled){
        unsigned char *d = (unsigned char *)request->client_data.response_buf;
        int l = request->client_data.response_buf_filled;
#if !PLATFORM_BK7231N
        add_otadata(d, l);
#endif
      }
      break;
    case 2: // ended, write any remaining bytes to the sector
#if !PLATFORM_BK7231N
      close_ota();
#endif
      OTA_ResetProgress();
      addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"\rmyhttpclientcallback state %d total %d/%d", request->state, OTA_GetTotalBytes(), request->client_data.response_content_len);

      addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"Rebooting in 1 seconds...");

      // record this OTA
      CFG_IncrementOTACount();
      // make sure it's saved before reboot
	  CFG_Save_IfThereArePendingChanges();
#if ENABLE_BL_SHARED
      if (DRV_IsMeasuringPower())
      {
        BL09XX_SaveEmeteringStatistics();
      }
#endif
	  DRV_SavePowerMeterDriverStatistics();
      rtos_delay_milliseconds(1000);
      bk_reboot();
      break;
  }

  //rtos_delay_milliseconds(500);

  if (request->state == 2){
    //os_free(client_data->response_buf);
    client_data->response_buf = (void*)0;
    client_data->response_buf_len = 0;
  }
  //rtos_delay_milliseconds(100);

  return 0;
}

  // NOTE: these MUST persist
// note: url must have a '/' after host, else it can;t parse it..
static char url[256] = "http://raspberrypi:1880/firmware";
static const char *header = "";
static char *content_type = "text/csv";
static char *post_data = "";
#define BUF_SIZE 2048

char *http_buf = (void *)0;

void otarequest(const char *urlin){
  httprequest_t *request = &httprequest;
  if (request->state == 1){
    addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"********************http in progress, not starting another");
    return;
  }

  strncpy(url, urlin, sizeof(url));

  OTA_SetTotalBytes(0);
  memset(request, 0, sizeof(*request));
  httpclient_t *client = &request->client;
  httpclient_data_t *client_data = &request->client_data;

  if (http_buf == (void *)0){
    http_buf = os_malloc(BUF_SIZE+1);
    if (http_buf == (void *)0) {
        addLogAdv(LOG_INFO, LOG_FEATURE_OTA,"startrequest Malloc failed.");
        return;
    }
    memset(http_buf, 0, BUF_SIZE);
  }
  client_data->response_buf = http_buf;  //Sets a buffer to store the result.
  client_data->response_buf_len = BUF_SIZE;  //Sets the buffer size.
  HTTPClient_SetCustomHeader(client, header);  //Sets the custom header if needed.
  client_data->post_buf = post_data;  //Sets the user data to be posted.
  client_data->post_buf_len = strlen(post_data);  //Sets the post data length.
  client_data->post_content_type = content_type;  //Sets the content type.
  request->data_callback = &myhttpclientcallback;
  request->port = 80;//HTTP_PORT;
  request->url = url;
  request->method = HTTPCLIENT_GET;
  request->timeout = 10000;
  HTTPClient_Async_SendGeneric(request);
  //+2 Updating ota_status to 0 as before.
  OTA_ResetProgress();
  OTA_IncrementProgress(1);
 }

int http_rest_post_flash(http_request_t* request, int startaddr, int maxaddr)
{
#if PLATFORM_BK7231N
	return n_ota_post(request, startaddr, maxaddr);
#else
	int total = 0;
	int towrite = request->bodylen;
	char* writebuf = request->bodystart;
	int writelen = request->bodylen;
    int initial_addr = startaddr;

	ADDLOG_DEBUG(LOG_FEATURE_OTA, "OTA post len %d", request->contentLength);

	if (request->contentLength >= 0)
	{
		towrite = request->contentLength;
	}

	if (writelen < 0 || towrite <= 0 || startaddr < 0 || startaddr > maxaddr
		|| towrite > maxaddr - startaddr)
	{
		ADDLOG_DEBUG(LOG_FEATURE_OTA, "ABORTED: %d bytes to write", towrite);
		return http_rest_error(request, -20, "invalid length, or end beyond maxaddr");
	}

	init_ota(startaddr);

	do
	{
		//ADDLOG_DEBUG(LOG_FEATURE_OTA, "%d bytes to write", writelen);
		add_otadata((unsigned char*)writebuf, writelen);
		total += writelen;
		startaddr += writelen;
		towrite -= writelen;
		if (towrite > 0)
		{
			writebuf = request->received;
			writelen = recv(request->fd, writebuf, request->receivedLenmax, 0);
			if (writelen < 0)
			{
				ADDLOG_DEBUG(LOG_FEATURE_OTA, "recv returned %d - end of data - remaining %d", writelen, towrite);
			}
		}
	} while ((towrite > 0) && (writelen >= 0));
	close_ota();
	ADDLOG_DEBUG(LOG_FEATURE_OTA, "%d total bytes written", total);
	http_setup(request, httpMimeTypeJson);
	hprintf255(request, "{\"size\":%d}", total);
	poststr(request, NULL);
	if(initial_addr == START_ADR_OF_BK_PARTITION_OTA) CFG_IncrementOTACount();
	return 0;
#endif
}


