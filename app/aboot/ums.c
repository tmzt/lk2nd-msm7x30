// SPDX-License-Identifier: BSD-3-Clause
/*
 * USB Mass Storage gadget for lk2nd.
 *
 * `fastboot oem ums [target [rw]]` tears down the fastboot gadget and
 * re-enumerates as a USB Mass Storage device exposing one eMMC LUN, backed by
 * the lib/bio block devices lk2nd publishes per partition (wrp0p<index>) or for
 * the whole card (wrp0). The target defaults to target_ums_default_lun() and
 * user-facing names are mapped through target_ums_filter() (per-target policy);
 * "full" exposes the whole eMMC. The LUN is read-only unless "rw" is given,
 * which target_ums_allow_rw() must permit. The boot menu's select key (Power),
 * Volume-Up, or a host eject tears UMS down and brings fastboot back. The hsusb
 * UDC is single-gadget, so this is a mode switch, not a composite device.
 */

#include <debug.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <printf.h>
#include <sys/types.h>
#include <platform.h>
#include <arch/ops.h>
#include <arch/defines.h>
#include <target.h>
#include <kernel/event.h>
#include <kernel/thread.h>
#include <dev/udc.h>
#include <lib/bio.h>
#include <partition_parser.h>
#include <lk2nd/hw/bdev.h>
#if WITH_LK2ND_DEVICE
#include <lk2nd/device/keys.h>		/* lk2nd_keys_pressed(), KEY_* */
#endif
#if WITH_LK2ND_DEVICE_MENU
#include <lk2nd/menu.h>			/* display_ums_screen() */
#endif

#include "fastboot.h"

/* ---- configuration -------------------------------------------------------- */
#define UMS_MAX_LUN	1		/* single LUN for now */
#define UMS_CHUNK	(64 * 1024)	/* bdev read granularity into ums_buf */
#define UMS_USB_XFER	(16 * 1024)	/* max bytes per bulk USB request */
#define UMS_POLL_MS	100		/* Vol-Up poll cadence while host idle */

/* ---- USB Mass Storage Bulk-Only Transport --------------------------------- */
#define CBW_SIGNATURE	0x43425355u	/* "USBC" */
#define CSW_SIGNATURE	0x53425355u	/* "USBS" */
#define CBW_LEN		31
#define CSW_LEN		13
#define CBW_FLAG_IN	0x80

#define CSW_GOOD	0
#define CSW_FAILED	1

struct cbw {
	uint32_t signature;
	uint32_t tag;
	uint32_t data_len;
	uint8_t  flags;
	uint8_t  lun;
	uint8_t  cdb_len;
	uint8_t  cdb[16];
} __attribute__((packed));

struct csw {
	uint32_t signature;
	uint32_t tag;
	uint32_t residue;
	uint8_t  status;
} __attribute__((packed));

/* ---- SCSI (the read-only subset we answer) -------------------------------- */
#define SCSI_TEST_UNIT_READY	0x00
#define SCSI_REQUEST_SENSE	0x03
#define SCSI_INQUIRY		0x12
#define SCSI_MODE_SENSE6	0x1a
#define SCSI_START_STOP_UNIT	0x1b
#define SCSI_PREVENT_ALLOW	0x1e
#define SCSI_READ_CAPACITY10	0x25
#define SCSI_READ10		0x28
#define SCSI_WRITE10		0x2a
#define SCSI_MODE_SENSE10	0x5a

#define SK_NO_SENSE		0x00
#define SK_MEDIUM_ERROR		0x03
#define SK_ILLEGAL_REQUEST	0x05
#define SK_DATA_PROTECT		0x07
#define ASC_NO_ADDITIONAL	0x00
#define ASC_WRITE_FAULT		0x0c
#define ASC_UNRECOVERED_READ	0x11
#define ASC_INVALID_OPCODE	0x20
#define ASC_LBA_OUT_OF_RANGE	0x21
#define ASC_WRITE_PROTECTED	0x27

/* USB Mass Storage class-specific ep0 requests */
#define MSC_GET_MAX_LUN		0xfe
#define MSC_BULK_RESET		0xff

/* ---- state ---------------------------------------------------------------- */
struct ums_lun {
	bdev_t  *bdev;
	uint64_t nblocks;
	uint32_t block_size;
	int      writable;
};

static struct ums_lun ums_luns[UMS_MAX_LUN];
static unsigned ums_nluns;

static struct udc_endpoint *ums_in, *ums_out;
static struct udc_endpoint *ums_eps[2];
static struct udc_request *ums_req;
static void *ums_buf;			/* single DMA bounce buffer (UMS_CHUNK) */
static int ums_inited;

static event_t ums_txn;
static volatile int ums_txn_status;
static volatile unsigned ums_txn_actual;
static volatile int ums_txn_done;

static event_t ums_online_evt;
static volatile int ums_online;
static volatile int ums_exit;		/* set when Vol-Up requests teardown */
static volatile int ums_fault;		/* set on a write error: bail after CSW */
static volatile int ums_eject;		/* set on a SCSI eject: bail after CSW */
static volatile int ums_session_active;	/* a UMS session is running */
static thread_t *ums_watch_thread;	/* Vol-Up watcher, created once */

static uint8_t sense_key, sense_asc, sense_ascq;

static void set_sense(uint8_t key, uint8_t asc, uint8_t ascq)
{
	sense_key = key;
	sense_asc = asc;
	sense_ascq = ascq;
}

/* ---- bulk transfer helpers (mirror app/aboot/fastboot.c hsusb path) ------- */
static void ums_complete(struct udc_request *req, unsigned actual, int status)
{
	ums_txn_actual = actual;
	ums_txn_status = status;
	ums_txn_done = 1;
	event_signal(&ums_txn, 0);
}

/*
 * Wait for the in-flight ums_req to complete. No timeout: the ums_watch()
 * thread polls Vol-Up off the transfer path and, on teardown, sets ums_exit
 * and signals ums_txn to wake us here; ums_complete() signals it on normal
 * completion. On teardown return -1, leaving the request queued for
 * ums_session()'s udc_stop() to flush (this hsusb driver implements no
 * udc_request_cancel). Returns 0 once the request completed.
 */
static int ums_wait_txn(void)
{
	for (;;) {
		event_wait(&ums_txn);
		if (ums_exit)
			return -1;
		if (ums_txn_done)
			return 0;
	}
}

/*
 * bulk IN (device -> host), blocking. Chunked at UMS_USB_XFER and looped: this
 * hsusb controller does not move a large transfer in a single request (it
 * stops short), so a one-shot queue would truncate the data phase. Returns
 * bytes sent or -1 (also on Vol-Up teardown; the caller unwinds to ums_run).
 */
static int ums_send(void *buf, unsigned len)
{
	unsigned char *p = buf;
	unsigned total = len;

	if (ums_exit)			/* torn down: do not re-queue ums_req */
		return -1;
	arch_clean_invalidate_cache_range((addr_t)buf, ROUNDUP(len, CACHE_LINE));
	while (len) {
		unsigned xfer = len > UMS_USB_XFER ? UMS_USB_XFER : len;

		ums_txn_done = 0;
		ums_req->buf = (void *)PA((addr_t)p);
		ums_req->length = xfer;
		ums_req->complete = ums_complete;
		if (udc_request_queue(ums_in, ums_req))
			return -1;
		if (ums_wait_txn() || ums_txn_status)
			return -1;
		p += xfer;
		len -= xfer;
	}
	return (int)total;
}

/* bulk OUT (host -> device), blocking + chunked. Returns bytes received or -1. */
static int ums_recv(void *buf, unsigned len)
{
	unsigned char *p = buf;
	unsigned got = 0;

	if (ums_exit)			/* torn down: do not re-queue ums_req */
		return -1;
	while (len) {
		unsigned xfer = len > UMS_USB_XFER ? UMS_USB_XFER : len;

		ums_txn_done = 0;
		ums_req->buf = (void *)PA((addr_t)p);
		ums_req->length = xfer;
		ums_req->complete = ums_complete;
		if (udc_request_queue(ums_out, ums_req))
			return -1;
		if (ums_wait_txn() || ums_txn_status)
			return -1;
		got += ums_txn_actual;
		p += ums_txn_actual;
		len -= ums_txn_actual;
		if (ums_txn_actual != xfer)	/* short OUT: host sent less */
			break;
	}
	arch_invalidate_cache_range((addr_t)buf, ROUNDUP(got, CACHE_LINE));
	return (int)got;
}

/*
 * Receive the next CBW on bulk OUT. ums_wait_txn() wakes every UMS_POLL_MS to
 * poll Vol-Up, so we exit even while the host is idle. Returns bytes or -1
 * (error or Vol-Up teardown -- ums_run() returns to fastboot either way).
 */
static int ums_recv_cbw(void *buf, unsigned len)
{
	if (ums_exit)
		return -1;
	ums_txn_done = 0;
	ums_req->buf = (void *)PA((addr_t)buf);
	ums_req->length = len;
	ums_req->complete = ums_complete;
	if (udc_request_queue(ums_out, ums_req))
		return -1;

	if (ums_wait_txn() || ums_txn_status)
		return -1;
	arch_invalidate_cache_range((addr_t)buf, ROUNDUP(ums_txn_actual, CACHE_LINE));
	return (int)ums_txn_actual;
}

/* ---- SCSI command responses (built into ums_buf) -------------------------- */
static unsigned ums_inquiry(unsigned lun, uint8_t *b)
{
	const char *label = ums_luns[lun].bdev->label;
	unsigned n;

	memset(b, 0, 36);
	b[0] = 0x00;		/* direct-access block device */
	b[1] = 0x80;		/* RMB: removable */
	b[2] = 0x04;		/* SPC-2 */
	b[3] = 0x02;		/* response data format */
	b[4] = 36 - 5;		/* additional length */
	memcpy(b + 8, "lk2nd   ", 8);		/* vendor id (8) */
	memset(b + 16, ' ', 16);		/* product id (16) */
	if (label) {
		n = strlen(label);
		if (n > 16)
			n = 16;
		memcpy(b + 16, label, n);
	}
	memcpy(b + 32, "0001", 4);		/* revision (4) */
	return 36;
}

static unsigned ums_read_capacity(unsigned lun, uint8_t *b)
{
	uint32_t last = (uint32_t)(ums_luns[lun].nblocks - 1);
	uint32_t bs = ums_luns[lun].block_size;

	b[0] = last >> 24; b[1] = last >> 16; b[2] = last >> 8; b[3] = last;
	b[4] = bs >> 24;   b[5] = bs >> 16;   b[6] = bs >> 8;   b[7] = bs;
	return 8;
}

static unsigned ums_mode_sense6(unsigned lun, uint8_t *b)
{
	memset(b, 0, 4);
	b[0] = 3;		/* mode data length (remaining) */
	b[2] = ums_luns[lun].writable ? 0x00 : 0x80;	/* device-specific: WP */
	return 4;
}

static unsigned ums_mode_sense10(unsigned lun, uint8_t *b)
{
	memset(b, 0, 8);
	b[1] = 6;		/* mode data length */
	b[3] = ums_luns[lun].writable ? 0x00 : 0x80;	/* device-specific: WP */
	return 8;
}

static unsigned ums_request_sense(uint8_t *b)
{
	memset(b, 0, 18);
	b[0] = 0x70;		/* current error, fixed format */
	b[2] = sense_key & 0x0f;
	b[7] = 10;		/* additional sense length */
	b[12] = sense_asc;
	b[13] = sense_ascq;
	set_sense(SK_NO_SENSE, ASC_NO_ADDITIONAL, 0);	/* clear after report */
	return 18;
}

/* Discard a host data-out phase (e.g. a rejected WRITE) so the host can
 * proceed to read the CSW without an endpoint stall. */
static void ums_drain(uint32_t len)
{
	while (len) {
		unsigned n = len > UMS_CHUNK ? UMS_CHUNK : len;
		int r = ums_recv(ums_buf, n);
		if (r <= 0)
			break;
		len -= r;
	}
}

static uint8_t ums_read10(unsigned lun, const struct cbw *cbw, uint32_t *residue)
{
	const uint8_t *c = cbw->cdb;
	uint32_t lba = ((uint32_t)c[2] << 24) | ((uint32_t)c[3] << 16) |
		       ((uint32_t)c[4] << 8) | c[5];
	uint32_t nblk = ((uint32_t)c[7] << 8) | c[8];
	uint32_t bs = ums_luns[lun].block_size;
	uint32_t per = UMS_CHUNK / bs;

	*residue = cbw->data_len;

	if ((uint64_t)lba + nblk > ums_luns[lun].nblocks) {
		set_sense(SK_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE, 0);
		return CSW_FAILED;
	}

	while (nblk) {
		uint32_t blks = nblk > per ? per : nblk;

		if (bio_read_block(ums_luns[lun].bdev, ums_buf, lba, blks) < 0) {
			set_sense(SK_MEDIUM_ERROR, ASC_UNRECOVERED_READ, 0);
			return CSW_FAILED;
		}
		if (ums_send(ums_buf, blks * bs) < 0)
			return CSW_FAILED;

		*residue -= blks * bs;
		lba += blks;
		nblk -= blks;
	}
	set_sense(SK_NO_SENSE, ASC_NO_ADDITIONAL, 0);
	return CSW_GOOD;
}

static uint8_t ums_write10(unsigned lun, const struct cbw *cbw, uint32_t *residue)
{
	const uint8_t *c = cbw->cdb;
	uint32_t lba = ((uint32_t)c[2] << 24) | ((uint32_t)c[3] << 16) |
		       ((uint32_t)c[4] << 8) | c[5];
	uint32_t nblk = ((uint32_t)c[7] << 8) | c[8];
	uint32_t bs = ums_luns[lun].block_size;
	uint32_t per = UMS_CHUNK / bs;

	*residue = cbw->data_len;

	if (!ums_luns[lun].writable) {
		ums_drain(cbw->data_len);	/* eat the data-out phase, then NAK */
		set_sense(SK_DATA_PROTECT, ASC_WRITE_PROTECTED, 0);
		return CSW_FAILED;
	}
	if ((uint64_t)lba + nblk > ums_luns[lun].nblocks) {
		ums_drain(cbw->data_len);
		set_sense(SK_ILLEGAL_REQUEST, ASC_LBA_OUT_OF_RANGE, 0);
		return CSW_FAILED;
	}

	while (nblk) {
		uint32_t blks = nblk > per ? per : nblk;
		unsigned want = blks * bs;

		if (ums_recv(ums_buf, want) != (int)want)
			return CSW_FAILED;
		if (bio_write_block(ums_luns[lun].bdev, ums_buf, lba, blks) < 0) {
			dprintf(CRITICAL,
				"ums: write failed on %s at lba %u (%u blk); "
				"returning to fastboot\n",
				ums_luns[lun].bdev->name, lba, blks);
			set_sense(SK_MEDIUM_ERROR, ASC_WRITE_FAULT, 0);
			ums_fault = 1;	/* tear down after the CSW is sent */
			return CSW_FAILED;
		}
		*residue -= want;
		lba += blks;
		nblk -= blks;
	}
	set_sense(SK_NO_SENSE, ASC_NO_ADDITIONAL, 0);
	return CSW_GOOD;
}

/* ---- per-CBW dispatch ----------------------------------------------------- */
static void ums_handle(const struct cbw *cbw)
{
	uint8_t lun = cbw->lun & 0x0f;
	uint8_t op = cbw->cdb[0];
	uint8_t status = CSW_GOOD;
	uint32_t residue = cbw->data_len;
	unsigned rlen = 0;
	struct csw *csw;

	if (lun >= ums_nluns) {
		set_sense(SK_ILLEGAL_REQUEST, ASC_INVALID_OPCODE, 0);
		status = CSW_FAILED;
		goto csw;
	}

	switch (op) {
	case SCSI_TEST_UNIT_READY:
	case SCSI_PREVENT_ALLOW:
		residue = 0;
		break;
	case SCSI_START_STOP_UNIT:
		/*
		 * The host's "safely remove" / eject sends START STOP UNIT with
		 * LOEJ set; treat it like Vol-Up and return to fastboot once this
		 * command's CSW has been sent (ums_run() checks ums_eject).
		 */
		if (cbw->cdb[4] & 0x02)
			ums_eject = 1;
		residue = 0;
		break;
	case SCSI_INQUIRY:
		rlen = ums_inquiry(lun, ums_buf);
		break;
	case SCSI_READ_CAPACITY10:
		rlen = ums_read_capacity(lun, ums_buf);
		break;
	case SCSI_MODE_SENSE6:
		rlen = ums_mode_sense6(lun, ums_buf);
		break;
	case SCSI_MODE_SENSE10:
		rlen = ums_mode_sense10(lun, ums_buf);
		break;
	case SCSI_REQUEST_SENSE:
		rlen = ums_request_sense(ums_buf);
		break;
	case SCSI_READ10:
		status = ums_read10(lun, cbw, &residue);
		goto csw;
	case SCSI_WRITE10:
		status = ums_write10(lun, cbw, &residue);
		goto csw;
	default:
		/* unsupported: drain any data-out phase, then fail */
		if (!(cbw->flags & CBW_FLAG_IN) && cbw->data_len)
			ums_drain(cbw->data_len);
		set_sense(SK_ILLEGAL_REQUEST, ASC_INVALID_OPCODE, 0);
		status = CSW_FAILED;
		goto csw;
	}

	if (rlen) {
		unsigned send = rlen < cbw->data_len ? rlen : cbw->data_len;

		if (send && ums_send(ums_buf, send) < 0)
			status = CSW_FAILED;
		residue = cbw->data_len - send;
	}

csw:
	csw = ums_buf;
	csw->signature = CSW_SIGNATURE;
	csw->tag = cbw->tag;
	csw->residue = residue;
	csw->status = status;
	ums_send(ums_buf, CSW_LEN);
}

/* ---- service loop --------------------------------------------------------- */
static void ums_run(void)
{
	/* Wait for enumeration; Vol-Up (via ums_watch) can still abort here. */
	while (!ums_online) {
		event_wait(&ums_online_evt);
		if (ums_exit)
			return;
	}
	dprintf(INFO, "ums: online, serving %u LUN(s); Select or Vol-Up to exit\n",
		ums_nluns);
#if WITH_LK2ND_DEVICE_MENU
	{
		const char *nm = ums_luns[0].bdev->label;

		menu_show_disk(nm ? nm : ums_luns[0].bdev->name,
			       ums_luns[0].writable);
	}
#endif

	for (;;) {
		struct cbw cbw;
		int n;

		if (ums_exit)			/* teardown requested between commands */
			return;

		n = ums_recv_cbw(ums_buf, CBW_LEN);
		if (n < 0)			/* error or Vol-Up: return to fastboot */
			return;
		if ((unsigned)n < CBW_LEN)
			continue;

		memcpy(&cbw, ums_buf, sizeof(cbw));	/* parse off the DMA buffer */
		if (cbw.signature != CBW_SIGNATURE)
			continue;

		ums_handle(&cbw);
		if (ums_exit)			/* Vol-Up during the data/CSW phase */
			return;
		if (ums_fault) {		/* write error: CSW sent, now bail */
			dprintf(INFO, "ums: write fault, returning to fastboot\n");
			return;
		}
		if (ums_eject) {		/* host ejected: CSW sent, now bail */
			dprintf(INFO, "ums: host ejected, returning to fastboot\n");
			return;
		}
	}
}

/* ---- gadget glue ---------------------------------------------------------- */
static void ums_notify(struct udc_gadget *gadget, unsigned event)
{
	(void)gadget;
	if (event == UDC_EVENT_ONLINE) {
		ums_online = 1;
		event_signal(&ums_online_evt, 0);
	} else if (event == UDC_EVENT_OFFLINE) {
		ums_online = 0;
	}
}

static int ums_setup(struct udc_gadget *gadget, const struct setup_packet *s,
		     void **data, unsigned *len)
{
	static uint8_t maxlun;

	(void)gadget;
	if ((s->type & 0x60) != 0x20)		/* class-type requests only */
		return 0;

	switch (s->request) {
	case MSC_GET_MAX_LUN:
		maxlun = ums_nluns ? ums_nluns - 1 : 0;
		*data = &maxlun;
		*len = 1;
		return 1;
	case MSC_BULK_RESET:
		*len = 0;			/* just ack */
		return 1;
	}
	return 0;
}

static struct udc_gadget ums_gadget = {
	.notify		= ums_notify,
	.ifc_class	= 0x08,			/* Mass Storage */
	.ifc_subclass	= 0x06,			/* SCSI transparent */
	.ifc_protocol	= 0x50,			/* Bulk-Only */
	.ifc_endpoints	= 2,
	.ifc_string	= "lk2nd-ums",
	.ept		= ums_eps,
	.setup		= ums_setup,
};

static struct udc_device ums_udc_device = {
	.vendor_id	= 0x18d1,
	.product_id	= 0x4ee7,
	.version_id	= 0x0100,
	.manufacturer	= "lk2nd",
	.product	= "lk2nd UMS",
	.serialno	= "lk2nd",
};

/*
 * Has the user asked to return to fastboot? The boot menu's select key (Power
 * on this device) is the primary "return" key; Volume-Up works too. Without
 * the lk2nd device keys, fall back to the target Volume-Up hook.
 */
static int ums_exit_requested(void)
{
#if WITH_LK2ND_DEVICE
	return lk2nd_keys_pressed(KEY_POWER) || lk2nd_keys_pressed(KEY_VOLUMEUP);
#else
	return target_volume_up();
#endif
}

/*
 * Exit-key watcher. A dedicated thread keeps the key poll off the USB transfer
 * path: while a session is active it reads the exit key every UMS_POLL_MS and,
 * when pressed, requests teardown (ums_exit) and signals both wait events so a
 * thread blocked in a transfer or in the pre-online wait wakes and unwinds.
 * Created once and left running; idle (just sleeping) when no session is up.
 */
static int ums_watch(void *arg)
{
	(void)arg;
	for (;;) {
		thread_sleep(UMS_POLL_MS);
		if (!ums_session_active || ums_exit)
			continue;
		if (ums_exit_requested()) {
			ums_exit = 1;
			event_signal(&ums_txn, 0);	/* wake a blocked transfer */
			event_signal(&ums_online_evt, 0);	/* and pre-online wait */
		}
	}
	return 0;
}

/* Once-only resources independent of the controller (events, DMA buffer and
 * the Vol-Up watcher thread). Endpoints and the request are (re)allocated per
 * session after udc_init(), because udc_stop()+udc_init() reset the controller
 * and its queue heads. */
static int ums_resources_init(void)
{
	if (ums_inited)
		return 0;

	event_init(&ums_txn, 0, EVENT_FLAG_AUTOUNSIGNAL);
	event_init(&ums_online_evt, 0, EVENT_FLAG_AUTOUNSIGNAL);

	ums_buf = memalign(CACHE_LINE, ROUNDUP(UMS_CHUNK, CACHE_LINE));
	if (!ums_buf)
		return -1;

	ums_watch_thread = thread_create("ums-exit", ums_watch, NULL,
					 DEFAULT_PRIORITY, DEFAULT_STACK_SIZE);
	if (!ums_watch_thread)
		return -1;
	thread_resume(ums_watch_thread);

	ums_inited = 1;
	return 0;
}

static void ums_add_lun(bdev_t *bd, const char *what, int writable)
{
	ums_luns[ums_nluns].bdev = bd;
	ums_luns[ums_nluns].nblocks = bd->block_count;
	ums_luns[ums_nluns].block_size = bd->block_size;
	ums_luns[ums_nluns].writable = writable;
	dprintf(INFO, "ums: LUN%u = %s %llu x %u (%s)\n", ums_nluns, what,
		(unsigned long long)bd->block_count, bd->block_size,
		writable ? "rw" : "ro");
	ums_nluns++;
}

/*
 * Expose one LUN. "full" exposes the whole eMMC (always read-only); any other
 * target is a partition name (mapped via target_ums_filter()), writable only if
 * want_write is set (the caller restricts that). Returns the LUN count (0/1).
 */
static unsigned ums_build_lun(const char *target, int want_write)
{
	char name[32];
	bdev_t *bd;
	int idx;

	ums_nluns = 0;

	if (!strcmp(target, "full")) {
		bd = bio_open("wrp0");
		if (bd)
			ums_add_lun(bd, "wrp0 (whole eMMC)", 0);
		return ums_nluns;
	}

	target = target_ums_filter(target);
	idx = partition_get_index(target);
	if (idx < 0) {
		dprintf(INFO, "ums: partition '%s' not found\n", target);
		return 0;
	}
	snprintf(name, sizeof(name), "wrp0p%d", idx);
	bd = bio_open(name);
	if (bd)
		ums_add_lun(bd, target, want_write);
	return ums_nluns;
}

/* fastboot -> UMS -> (Vol-Up) -> fastboot. Single-gadget UDC: a mode switch. */
static void ums_session(void)
{
	ums_online = 0;
	ums_exit = 0;
	ums_fault = 0;
	ums_eject = 0;
	ums_session_active = 1;

	/*
	 * fastboot -> UMS. udc_stop() resets the controller, so a full
	 * udc_init() is required to bring it back into device mode; that also
	 * reallocates the endpoint queue heads, so allocate the UMS bulk
	 * endpoints and request fresh afterwards.
	 */
	udc_stop();
	udc_unregister_current_gadget();
	udc_init(&ums_udc_device);
	ums_in = udc_endpoint_alloc(UDC_TYPE_BULK_IN, 512);
	ums_out = udc_endpoint_alloc(UDC_TYPE_BULK_OUT, 512);
	ums_req = udc_request_alloc();
	if (!ums_in || !ums_out || !ums_req) {
		dprintf(CRITICAL, "ums: endpoint/request alloc failed\n");
		goto back;
	}
	ums_eps[0] = ums_in;
	ums_eps[1] = ums_out;
	udc_register_gadget(&ums_gadget);
	udc_start();

	ums_run();

back:
	ums_session_active = 0;
#if WITH_LK2ND_DEVICE_MENU
	menu_hide_disk();		/* pop the "Disk mode" screen */
#endif
	/* UMS -> fastboot: reset + re-init again; fastboot re-allocates its own. */
	dprintf(INFO, "ums: returning to fastboot\n");
	udc_stop();
	udc_unregister_current_gadget();
	fastboot_gadget_restart();
}

/*
 * fastboot oem ums [target [rw]]
 *   (none)      -> target_ums_default_lun(), read-only
 *   full        -> whole eMMC, read-only
 *   <name>      -> that partition (mapped via target_ums_filter()), read-only
 *   <name> rw   -> read-write; only where target_ums_allow_rw() permits
 */
static void cmd_oem_ums(const char *arg, void *data, unsigned sz)
{
	char target[32];
	const char *mode = "";
	int want_write;

	(void)data; (void)sz;

	/* Parse "[target [mode]]"; the target defaults to the device's LUN. */
	if (arg && arg[0]) {
		unsigned i = 0;

		while (arg[i] && arg[i] != ' ' && i < sizeof(target) - 1) {
			target[i] = arg[i];
			i++;
		}
		target[i] = '\0';
		mode = arg + i;
		while (*mode == ' ')
			mode++;
	} else {
		snprintf(target, sizeof(target), "%s", target_ums_default_lun());
	}
	want_write = !strcmp(mode, "rw");

	/* Writes are allowed only where the target marks the partition writable;
	 * "full" (the whole eMMC) is always read-only. */
	if (want_write) {
		if (!strcmp(target, "full")) {
			fastboot_fail("ums: rw not allowed for full");
			return;
		}
		if (!target_ums_allow_rw(target_ums_filter(target))) {
			char msg[MAX_RSP_SIZE];

			snprintf(msg, sizeof(msg), "ums: rw not allowed for %s", target);
			fastboot_fail(msg);
			return;
		}
	}

	lk2nd_bdev_init();		/* the fastboot path skips lk2nd_boot() */

	if (ums_resources_init()) {
		fastboot_fail("ums: resource alloc failed");
		return;
	}
	if (!ums_build_lun(target, want_write)) {
		fastboot_fail("ums: target not found (try 'full')");
		return;
	}

	{
		bdev_t *bd = ums_luns[0].bdev;
		char info[MAX_RSP_SIZE];

		/* Report the resolved mapping (target -> bdev, mode) to the host. */
		snprintf(info, MAX_RSP_SIZE - 4, "ums: %s -> %s (%llu blocks, %s)",
			 target, bd->name, (unsigned long long)bd->block_count,
			 ums_luns[0].writable ? "rw" : "ro");
		dprintf(INFO, "%s\n", info);
		fastboot_info(info);
	}

	fastboot_okay("");		/* ack over the still-up fastboot gadget */
	ums_session();
}
FASTBOOT_REGISTER("oem ums", cmd_oem_ums);
