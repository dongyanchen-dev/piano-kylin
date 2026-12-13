// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2025 piano-kali port. Trimmed minimal subset of the upstream
 * smcinvoke driver: /dev/smcinvoke char device + INVOKE/SERVER/ACCEPT
 * ioctls. Transport, interrupted-call continuation, wait queues and busy
 * handling are provided by the Qualcomm SCM core.
 */

#define pr_fmt(fmt) "smcinvoke: %s: " fmt, __func__

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/gfp.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/anon_inodes.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/ratelimit.h>
#include <linux/wait.h>
#include <linux/list.h>
#include <linux/sched.h>
#include <linux/kref.h>
#include <linux/of.h>
#include <linux/dma-mapping.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>

/* ------------------------------------------------------------------ */
/* Minimal uapi (normally in include/uapi/linux/smcinvoke.h)          */
/* ------------------------------------------------------------------ */

#define SMCINVOKE_IOC_MAGIC			0x98

/* _IOWR(0x98, 1, struct smcinvoke_cmd_req)   == 0xc0209801 */
#define SMCINVOKE_IOCTL_INVOKE_REQ		_IOWR(0x98, 1, struct smcinvoke_cmd_req)
/* _IOWR(0x98, 2, struct smcinvoke_accept)   == 0xc0389802 */
#define SMCINVOKE_IOCTL_ACCEPT_REQ		_IOWR(0x98, 2, struct smcinvoke_accept)
/* _IOWR(0x98, 3, struct smcinvoke_server)   == 0xc0109803 */
#define SMCINVOKE_IOCTL_SERVER_REQ		_IOWR(0x98, 3, struct smcinvoke_server)

#define SMCINVOKE_USERSPACE_OBJ_NULL		-1

struct smcinvoke_buf {
	__u64 addr;
	__u64 size;
};

struct smcinvoke_obj {
	__s64 fd;
	__s64 cb_server_fd;
	__s64 reserved;
};

union smcinvoke_arg {
	struct smcinvoke_buf b;
	struct smcinvoke_obj o;
};

struct smcinvoke_cmd_req {
	__u32 op;
	__u32 counts;
	__s32 result;
	__u32 argsize;
	__u64 args;
	__s64 reserved;
};

/*
 * 56 bytes, matching upstream and the vendor userspace library, which issues
 * this as _IOWR(0x98, 2, 56) == 0xc0389802.  (A 32-byte variant would come
 * out as 0xc0389802 and never reach this handler.)
 */
struct smcinvoke_accept {
	__u32 has_resp;
	__s32 result;
	__u32 op;
	__u32 counts;
	__s32 reserved;
	__u32 argsize;
	__u64 txn_id;
	__s64 cbobj_id;
	__u64 buf_len;
	__u64 buf_addr;
};

struct smcinvoke_server {
	__u64 cb_buf_size;
	__s64 reserved;
};

/* ------------------------------------------------------------------ */
/* Object / counts encoding (from upstream smcinvoke_object.h)        */
/* ------------------------------------------------------------------ */

#define OBJECT_COUNTS_MAX_BI	0xF
#define OBJECT_COUNTS_MAX_BO	0xF
#define OBJECT_COUNTS_MAX_OI	0xF
#define OBJECT_COUNTS_MAX_OO	0xF

#define OBJECT_COUNTS_NUM_BI(k)	((size_t)(((k) >> 0) & OBJECT_COUNTS_MAX_BI))
#define OBJECT_COUNTS_NUM_BO(k)	((size_t)(((k) >> 4) & OBJECT_COUNTS_MAX_BO))
#define OBJECT_COUNTS_NUM_OI(k)	((size_t)(((k) >> 8) & OBJECT_COUNTS_MAX_OI))
#define OBJECT_COUNTS_NUM_OO(k)	((size_t)(((k) >> 12) & OBJECT_COUNTS_MAX_OO))
#define OBJECT_COUNTS_NUM_buffers(k)	\
			(OBJECT_COUNTS_NUM_BI(k) + OBJECT_COUNTS_NUM_BO(k))
#define OBJECT_COUNTS_NUM_objects(k)	\
			(OBJECT_COUNTS_NUM_OI(k) + OBJECT_COUNTS_NUM_OO(k))

#define OBJECT_COUNTS_INDEX_BI(k)	0
#define OBJECT_COUNTS_INDEX_BO(k)	\
			(OBJECT_COUNTS_INDEX_BI(k) + OBJECT_COUNTS_NUM_BI(k))
#define OBJECT_COUNTS_INDEX_OI(k)	\
			(OBJECT_COUNTS_INDEX_BO(k) + OBJECT_COUNTS_NUM_BO(k))
#define OBJECT_COUNTS_INDEX_OO(k)	\
			(OBJECT_COUNTS_INDEX_OI(k) + OBJECT_COUNTS_NUM_OI(k))
#define OBJECT_COUNTS_TOTAL(k)		\
			(OBJECT_COUNTS_INDEX_OO(k) + OBJECT_COUNTS_NUM_OO(k))

#define OBJECT_OP_RELEASE		0xFFFF

/* ------------------------------------------------------------------ */
/* Driver constants                                                    */
/* ------------------------------------------------------------------ */

#define SMCINVOKE_DEV			"smcinvoke"
#define SMCINVOKE_TZ_ROOT_OBJ		1
#define SMCINVOKE_TZ_OBJ_NULL		0
#define SMCINVOKE_ARGS_ALIGN_SIZE	(sizeof(u64))
#define SMCINVOKE_TZ_MIN_BUF_SIZE	4096
#define SMCINVOKE_IN_BUF_SIZE	0x1000UL	/* TZ answers OBJECT_ERROR_SIZE_IN for 44K */
#define SMCINVOKE_OUT_BUF_SIZE		(32 * 1024)	/* out = in + 4K on Android */

#define SMCINVOKE_OBJ_TYPE_TZ_OBJ	0
#define SMCINVOKE_OBJ_TYPE_SERVER	1

/* ------------------------------------------------------------------ */
/* Data structures                                                     */
/* ------------------------------------------------------------------ */

struct smcinvoke_file_data {
	u32 context_type;
	union {
		u32 tzhandle;
		u16 server_id;
	};
};

#define CB_TXN_QUEUED	0
#define CB_TXN_TAKEN	1
#define CB_TXN_DONE	2

struct smcinvoke_cb_txn {
	struct list_head node;
	u32 txn_id;
	int state;		/* CB_TXN_* */
	void *req;		/* copy of the TZ callback request */
	size_t req_len;
};

struct smcinvoke_server_info {
	struct list_head node;
	u16 server_id;
	size_t cb_buf_size;
	u32 next_txn_id;
	struct list_head reqs;
	struct kref refs;
	unsigned int queued;
	wait_queue_head_t req_wq;
	wait_queue_head_t rsp_wq;
	bool defunct;
};

#define SMCINVOKE_RESULT_INBOUND_REQ_NEEDED	3

#define TZHANDLE_GET_SERVER(h)	((u16)((h) & 0xFFFF))
#define TZHANDLE_GET_OBJID(h)	(((h) >> 16) & 0x7FFF)

#define OBJECT_ERROR_INVALID	2
#define OBJECT_ERROR_KMEM	7
#define OBJECT_ERROR_DEFUNCT	(-90)
#define OBJECT_ERROR_ABORT	(-91)

/* TZ-side wire format of the inbound buffer:
 * ---------------------------------------------------------------------------
 * | tzhandle | op | counts | ptr|size |ptr|size...|handle|handle|...| payload |
 * ---------------------------------------------------------------------------
 */
struct smcinvoke_buf_hdr {
	u32 offset;
	u32 size;
};

union smcinvoke_tz_args {
	struct smcinvoke_buf_hdr b;
	s32 handle;
};

/* Inbound request from TZ to a userspace callback object. */
struct smcinvoke_tzcb_req {
	s32 result;
	struct {
		u32 tzhandle;
		u32 op;
		u32 counts;
	} hdr;
	union smcinvoke_tz_args args[];
};

struct smcinvoke_msg_hdr {
	u32 tzhandle;
	u32 op;
	u32 counts;
};

struct smcinvoke_shm {
	void *vaddr;
	dma_addr_t paddr;
	size_t size;
};

/* Exported on piano for the vendor client transport. */
extern struct qcom_tzmem_pool *qcom_scm_get_tzmem_pool(void);

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static DEFINE_MUTEX(g_smcinvoke_lock);
static LIST_HEAD(g_servers);
static u32 g_next_server_id = 1;

/* Caller must hold g_smcinvoke_lock. */
static struct smcinvoke_server_info *find_server_locked(u16 id)
{
	struct smcinvoke_server_info *s;

	list_for_each_entry(s, &g_servers, node)
		if (s->server_id == id)
			return s;
	return NULL;
}

static void free_server(struct kref *refs)
{
	struct smcinvoke_server_info *srv =
		container_of(refs, struct smcinvoke_server_info, refs);

	kfree(srv);
}

static const struct file_operations g_smcinvoke_fops;

static struct miscdevice smcinvoke_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "smcinvoke",
	.mode = 0600,
	.fops = &g_smcinvoke_fops,
};

/* ------------------------------------------------------------------ */
/* SHM allocation                                                      */
/* ------------------------------------------------------------------ */

static int smcinvoke_alloc_shm(struct smcinvoke_shm *shm, size_t size)
{
	size_t padded;
	struct qcom_tzmem_pool *pool;

	if (WARN_ON(!shm || !size))
		return -EINVAL;

	/* TZ side wants page multiples */
	padded = PAGE_ALIGN(size);
	if (padded == 0)
		return -EINVAL;

	/*
	 * Allocate through the TZ memory pool.  That pool already owns the
	 * single SHM bridge the secure world accepts.  Two alternatives were
	 * measured on this SM8750 board and both fail:
	 *   - qcom_scm_shm_bridge_create() on top of buddy pages returns
	 *     -EBUSY because tzmem already registered a bridge, and
	 *   - plain buddy pages without any bridge are rejected by QSEE
	 *     (QSEECOM_RESULT_FAILURE).
	 */
	pool = qcom_scm_get_tzmem_pool();
	if (!pool)
		return -ENODEV;

	shm->vaddr = qcom_tzmem_alloc(pool, padded, GFP_KERNEL);
	if (!shm->vaddr)
		return -ENOMEM;

	memset(shm->vaddr, 0, padded);
	shm->paddr = qcom_tzmem_to_phys(shm->vaddr);
	shm->size = padded;
	return 0;
}

static void smcinvoke_free_shm(struct smcinvoke_shm *shm)
{
	if (!shm || !shm->vaddr)
		return;

	qcom_tzmem_free(shm->vaddr);
	memset(shm, 0, sizeof(*shm));
}

/* ------------------------------------------------------------------ */
/* SCM invocation                                                      */
/* ------------------------------------------------------------------ */

/*
 * Deliver a TZ callback request to the userspace server that owns the target
 * callback object, wait for its answer, and leave that answer in the out
 * buffer so the SMC can be re-issued as a CB response.
 */
static void process_inbound_req(struct smcinvoke_shm *out_shm)
{
	struct smcinvoke_tzcb_req *req = out_shm->vaddr;
	struct smcinvoke_server_info *srv;
	struct smcinvoke_cb_txn *txn;
	u32 server_id;
	long wret;

	if (out_shm->size < sizeof(*req)) {
		pr_err("inbound request shorter than its header\n");
		return;
	}

	if (OBJECT_COUNTS_NUM_objects(req->hdr.counts) || (req->hdr.counts & ~0xffffU)) {
		req->result = OBJECT_ERROR_INVALID;
		return;
	}
	server_id = TZHANDLE_GET_SERVER(req->hdr.tzhandle);


	txn = kzalloc(sizeof(*txn), GFP_KERNEL);
	if (!txn) {
		req->result = OBJECT_ERROR_KMEM;
		return;
	}
	txn->req = kmemdup(req, out_shm->size, GFP_KERNEL);
	if (!txn->req) {
		kfree(txn);
		req->result = OBJECT_ERROR_KMEM;
		return;
	}
	/*
	 * The userspace side only offers cb_buf_size bytes per callback, so
	 * never queue more than that - otherwise ACCEPT would have to drop the
	 * request even though its head fits.
	 */
	txn->req_len = out_shm->size;
	txn->state = CB_TXN_QUEUED;
	INIT_LIST_HEAD(&txn->node);

	mutex_lock(&g_smcinvoke_lock);
	srv = find_server_locked(server_id);
	if (!srv) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_err("no server for id %u\n", server_id);
		req->result = OBJECT_ERROR_DEFUNCT;
		kfree(txn->req);
		kfree(txn);
		return;
	}
	if (srv->cb_buf_size && txn->req_len > srv->cb_buf_size)
		txn->req_len = srv->cb_buf_size;
	/* The invoking thread owns its transaction until the wait completes. */
	kref_get(&srv->refs);
	WRITE_ONCE(srv->queued, srv->queued + 1);
	txn->txn_id = ++srv->next_txn_id;
	list_add_tail(&txn->node, &srv->reqs);
	mutex_unlock(&g_smcinvoke_lock);

	wake_up_interruptible_all(&srv->req_wq);

	wret = wait_event_interruptible_timeout(srv->rsp_wq,
						READ_ONCE(txn->state) == CB_TXN_DONE ||
						READ_ONCE(srv->defunct),
						5 * HZ);

	mutex_lock(&g_smcinvoke_lock);
	list_del(&txn->node);
	if (txn->state == CB_TXN_QUEUED)
		WRITE_ONCE(srv->queued, srv->queued - 1);
	if (txn->state == CB_TXN_DONE)
		memcpy(out_shm->vaddr, txn->req, txn->req_len);
	else
		req->result = OBJECT_ERROR_ABORT;
	mutex_unlock(&g_smcinvoke_lock);

	pr_debug("inbound req txn=%u done state=%d wret=%ld\n",
		txn->txn_id, txn->state, wret);
	kref_put(&srv->refs, free_server);

	kfree(txn->req);
	kfree(txn);
}

#define TZCB_ARG_ALIGN	8

static inline size_t tzcb_align(size_t v)
{
	return (v + (TZCB_ARG_ALIGN - 1)) & ~(size_t)(TZCB_ARG_ALIGN - 1);
}

/*
 * Convert a TZ callback request into the layout userspace expects: an array of
 * union smcinvoke_arg at buf_addr, with the payload bytes laid out after it.
 * The TZ wire format is 8-byte {offset,size} descriptors with the payload
 * inline, which is not the same thing.
 */
static int tzcb_to_user(const struct smcinvoke_tzcb_req *req, size_t req_len,
			u64 ubuf, u32 ulen)
{
	const union smcinvoke_tz_args *tz = req->args;
	u32 total = OBJECT_COUNTS_TOTAL(req->hdr.counts);
	size_t off = sizeof(union smcinvoke_arg) * total;
	u32 i;

	if (!ubuf || ulen < off || struct_size(req, args, total) > req_len)
		return -EINVAL;

	for (i = 0; i < total; i++) {
		union smcinvoke_arg a;

		memset(&a, 0, sizeof(a));

		if (i < OBJECT_COUNTS_INDEX_BO(req->hdr.counts)) {
			/* buffer in: give userspace an address and copy the data */
			size_t sz = tz[i].b.size;

			if (!sz)
				continue;
			if (tz[i].b.offset > req_len ||
			    sz > req_len - tz[i].b.offset)
				return -EINVAL;
			off = tzcb_align(off);
			if (off + sz > ulen)
				return -EINVAL;
			a.b.addr = ubuf + off;
			a.b.size = sz;
			if (copy_to_user((void __user *)(uintptr_t)(ubuf + i * sizeof(a)),
					 &a, sizeof(a)))
				return -EFAULT;
			if (copy_to_user((void __user *)(uintptr_t)a.b.addr,
					 (const u8 *)req + tz[i].b.offset, sz))
				return -EFAULT;
			off += sz;
		} else {
			/* buffer out (and objects, passed through as-is) */
			size_t sz = tz[i].b.size;

			if (i < OBJECT_COUNTS_INDEX_OI(req->hdr.counts)) {
				off = tzcb_align(off);
				/*
				 * TZ may ask for more room than the caller offered
				 * once the argument table is accounted for.  Hand
				 * out what is left instead of dropping the whole
				 * request - the library reports the short length
				 * back to TZ, which is better than a 5 s timeout.
				 */
				if (off >= ulen) {
					pr_warn_ratelimited("cb: no room for buffer %u (off %zu ulen %u)\n",
							    i, off, ulen);
					return -EINVAL;
				}
				if (sz > ulen - off) {
					pr_warn_ratelimited("cb: clamping buffer %u from %zu to %zu\n",
							    i, sz, ulen - off);
					sz = ulen - off;
				}
				a.b.addr = ubuf + off;
				a.b.size = sz;
				off += sz;
			} else {
				/*
				 * Object in: hand userspace the same encoding it
				 * used on the way in.  A local callback object is
				 * -2 - objid; anything else would need an fd that
				 * this trimmed driver does not track.
				 */
				s32 h = tz[i].handle;

				if (h & 0x80000000)
					a.o.fd = -2 - (s64)TZHANDLE_GET_OBJID(h);
				else
					a.o.fd = h;
				a.o.cb_server_fd = -1;
				a.o.reserved = -1;
			}
			if (copy_to_user((void __user *)(uintptr_t)(ubuf + i * sizeof(a)),
					 &a, sizeof(a)))
				return -EFAULT;
		}
	}
	return 0;
}

/*
 * Reverse direction: userspace answer -> TZ wire format.
 *
 * Mirrors marshal_out_tzcb_req(): carry the result, stop there when it is not
 * zero, copy buffer-out payloads into the offsets TZ itself asked for (they
 * are not recomputed) and translate object-out handles.
 */
static int tzcb_from_user(struct smcinvoke_tzcb_req *req, size_t req_len,
			  u64 ubuf, u32 ulen, s32 result)
{
	union smcinvoke_tz_args *tz = req->args;
	u32 total = OBJECT_COUNTS_TOTAL(req->hdr.counts);
	u32 i;

	if (struct_size(req, args, total) > req_len ||
	    (!result && total * sizeof(union smcinvoke_arg) > ulen))
		return -EINVAL;
	req->result = result;
	pr_debug("cb answer: result=%d counts=0x%x\n", result, req->hdr.counts);
	if (result)
		return 0;

	/*
	 * Clear everything past the buffers.  TZ reads that tail as a
	 * piggyback message (version/op/counts); stale bytes from the request
	 * look like an OBJECT_OP_RELEASE request and the whole answer is
	 * rejected with BADOBJ.  The vendor does the same memset in
	 * process_piggyback_cb_data().
	 */
	{
		u32 max_off = 0, max_sz = 0;
		unsigned int k;

		for (k = 0; k < OBJECT_COUNTS_NUM_BI(req->hdr.counts) +
				     OBJECT_COUNTS_NUM_BO(req->hdr.counts); k++) {
			if (tz[k].b.offset > max_off) {
				max_off = tz[k].b.offset;
				max_sz = tz[k].b.size;
			}
		}
		if (max_off) {
			size_t tail = (size_t)max_off + max_sz;

			tail = (tail + SMCINVOKE_ARGS_ALIGN_SIZE - 1) &
			       ~(size_t)(SMCINVOKE_ARGS_ALIGN_SIZE - 1);
			if (tail < req_len) {
				memset((u8 *)req + tail, 0, req_len - tail);
				pr_debug("cb tail cleared from 0x%zx to 0x%zx\n",
					tail, req_len);
			}
		}
	}

	for (i = 0; i < total; i++) {
		union smcinvoke_arg a;

		if (copy_from_user(&a, (void __user *)(uintptr_t)
				   (ubuf + i * sizeof(a)), sizeof(a)))
			return -EFAULT;

		if (i < OBJECT_COUNTS_INDEX_BO(req->hdr.counts))
			continue;	/* buffer in: already in place */

		if (i >= OBJECT_COUNTS_INDEX_OI(req->hdr.counts) &&
		    i < OBJECT_COUNTS_INDEX_OO(req->hdr.counts))
			continue;

		/* This transport only supports buffer-only callback replies. */
		if (i >= OBJECT_COUNTS_INDEX_OO(req->hdr.counts))
			return -EOPNOTSUPP;

		/* buffer out: write where TZ expects it */
		if (a.b.size > tz[i].b.size)
			return -EINVAL;
		if (tz[i].b.offset > req_len ||
		    a.b.size > req_len - tz[i].b.offset)
			return -EINVAL;
		if (a.b.size &&
		    copy_from_user((u8 *)req + tz[i].b.offset,
				   (void __user *)(uintptr_t)a.b.addr,
				   a.b.size))
			return -EFAULT;
		tz[i].b.size = a.b.size;
	}
	return 0;
}

static int smcinvoke_scm_call(struct smcinvoke_shm *in_shm,
			       struct smcinvoke_shm *out_shm, s32 *result)
{
	u64 status = 0, type = 0;
	int ret, rounds = 0;

	ret = qcom_scm_qtee_invoke_smc(in_shm->paddr, in_shm->size,
				       out_shm->paddr, out_shm->size,
				       &status, &type);
	while (!ret && type == SMCINVOKE_RESULT_INBOUND_REQ_NEEDED) {
		if (rounds++ == 8)
			return -ELOOP;
		process_inbound_req(out_shm);
		ret = qcom_scm_qtee_callback_response(out_shm->paddr,
						       out_shm->size,
						       &status, &type);
	}
	if (ret)
		return ret;
	if (type)
		return -EPROTO;

	*result = (s32)status;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Object helpers                                                      */
/* ------------------------------------------------------------------ */

/* Reserve all output descriptors before invoking the service. Only publish
 * them after both user copies succeed. Each file owns one remote reference.
 */
struct smcinvoke_pending_fd {
	int fd;
	struct file *file;
};

static int prepare_object_fd(struct smcinvoke_pending_fd *entry, u32 type, u32 id)
{
	struct smcinvoke_file_data *ctx;
	struct file *file;
	int fd;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	ctx->context_type = type;
	if (type == SMCINVOKE_OBJ_TYPE_SERVER)
		ctx->server_id = id;
	else
		ctx->tzhandle = id;

	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		kfree(ctx);
		return fd;
	}
	file = anon_inode_getfile(SMCINVOKE_DEV, &g_smcinvoke_fops, ctx, O_RDWR);
	if (IS_ERR(file)) {
		put_unused_fd(fd);
		kfree(ctx);
		return PTR_ERR(file);
	}
	entry->fd = fd;
	entry->file = file;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Userspace handle -> TZ handle mapping                              */
/* ------------------------------------------------------------------ */

#define UHANDLE_IS_FD(h)	((h) >= 0)
#define UHANDLE_IS_NULL(h)	((h) == SMCINVOKE_USERSPACE_OBJ_NULL)
#define UHANDLE_IS_CB_OBJ(h)	((h) < SMCINVOKE_USERSPACE_OBJ_NULL)

/*
 * A file descriptor that points at a /dev/smcinvoke object carries its TZ
 * handle in private_data; anything else is not a TZ object we can pass to
 * the secure world.
 */
static int get_tzhandle_from_uhandle(s64 uhandle, s64 cb_server_fd,
				     u32 *tzhandle, struct file **pin)
{
	struct smcinvoke_file_data *ctx;
	bool callback = UHANDLE_IS_CB_OBJ(uhandle);
	s64 fd = callback ? cb_server_fd : uhandle;
	struct file *file;

	if (UHANDLE_IS_NULL(uhandle)) {
		*tzhandle = SMCINVOKE_TZ_OBJ_NULL;
		return 0;
	}

	if (fd < 0 || fd > INT_MAX || uhandle < -2 - 0x7fff)
		return -EBADF;
	file = fget(fd);
	if (!file)
		return -EBADF;
	if (file->f_op != &g_smcinvoke_fops || !file->private_data)
		goto bad;
	ctx = file->private_data;
	if (callback && ctx->context_type == SMCINVOKE_OBJ_TYPE_SERVER)
		*tzhandle = ((0x8000u | (u32)(-2 - uhandle)) << 16) | ctx->server_id;
	else if (!callback && ctx->context_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ &&
		 ctx->tzhandle > SMCINVOKE_TZ_ROOT_OBJ)
		*tzhandle = ctx->tzhandle;
	else
		goto bad;

	*pin = file;
	return 0;
bad:
	fput(file);
	return -EBADF;
}

/* ------------------------------------------------------------------ */
/* Marshalling                                                         */
/* ------------------------------------------------------------------ */

static int compute_in_msg_size(const struct smcinvoke_cmd_req *req,
			       const union smcinvoke_arg *args, size_t *size)
{
	size_t n = sizeof(struct smcinvoke_msg_hdr) +
		   OBJECT_COUNTS_TOTAL(req->counts) * sizeof(union smcinvoke_tz_args);
	size_t i;

	n = ALIGN(n, SMCINVOKE_ARGS_ALIGN_SIZE);
	for (i = 0; i < OBJECT_COUNTS_NUM_buffers(req->counts); i++) {
		if (args[i].b.size > U32_MAX ||
		    check_add_overflow(n, ALIGN(args[i].b.size, SMCINVOKE_ARGS_ALIGN_SIZE), &n) ||
		    n > U32_MAX)
			return -E2BIG;
	}
	*size = max_t(size_t, PAGE_ALIGN(n), SMCINVOKE_IN_BUF_SIZE);
	return 0;
}

static int marshal_in_invoke_req(const struct smcinvoke_cmd_req *req,
				 const union smcinvoke_arg *args_buf,
				 u32 tzhandle, u8 *buf, size_t buf_size, struct file **pins)
{
	int i = 0;
	int ret;
	size_t offset;
	union smcinvoke_tz_args *tz_args;
	const struct smcinvoke_msg_hdr msg_hdr = {
		tzhandle, req->op, req->counts};

	offset = sizeof(struct smcinvoke_msg_hdr) +
		 sizeof(union smcinvoke_tz_args) *
		 OBJECT_COUNTS_TOTAL(req->counts);

	if (buf_size < offset)
		return -EINVAL;

	*(struct smcinvoke_msg_hdr *)buf = msg_hdr;
	tz_args = (union smcinvoke_tz_args *)(buf + sizeof(struct smcinvoke_msg_hdr));

	if (!args_buf)
		return 0;

	/* BI: copy user payloads in, remember offset/size */
	for (i = 0; i < OBJECT_COUNTS_NUM_BI(req->counts); i++) {
		offset = ALIGN(offset, SMCINVOKE_ARGS_ALIGN_SIZE);
		if (args_buf[i].b.size > buf_size - offset)
			return -EINVAL;

		tz_args[i].b.offset = offset;
		tz_args[i].b.size = args_buf[i].b.size;
		if (copy_from_user(buf + offset,
				   u64_to_user_ptr(args_buf[i].b.addr),
				   args_buf[i].b.size))
			return -EFAULT;
		offset += args_buf[i].b.size;
	}

	/* BO: reserve space, payload comes back from TZ */
	for (i = OBJECT_COUNTS_INDEX_BO(req->counts);
	     i < OBJECT_COUNTS_INDEX_BO(req->counts) +
	     OBJECT_COUNTS_NUM_BO(req->counts); i++) {
		offset = ALIGN(offset, SMCINVOKE_ARGS_ALIGN_SIZE);
		if (args_buf[i].b.size > buf_size - offset)
			return -EINVAL;

		tz_args[i].b.offset = offset;
		tz_args[i].b.size = args_buf[i].b.size;
		offset += args_buf[i].b.size;
	}

	/* OI: real TZ handle for the input object */
	for (i = OBJECT_COUNTS_INDEX_OI(req->counts);
	     i < OBJECT_COUNTS_INDEX_OI(req->counts) +
	     OBJECT_COUNTS_NUM_OI(req->counts); i++) {
		u32 tzh = 0;

		ret = get_tzhandle_from_uhandle(args_buf[i].o.fd,
						 args_buf[i].o.cb_server_fd,
						 &tzh, &pins[i - OBJECT_COUNTS_INDEX_OI(req->counts)]);
		if (ret) {
			pr_err("bad input object fd %lld\n",
			       (long long)args_buf[i].o.fd);
			return ret;
		}
		/* the whole 8-byte slot must be written: TZ reads handle+size */
		tz_args[i].b.offset = (u32)tzh;
		tz_args[i].b.size = 0;
	}

	/* Output handles belong to QTEE. Mark unfilled slots explicitly. */
	for (i = OBJECT_COUNTS_INDEX_OO(req->counts);
	     i < OBJECT_COUNTS_TOTAL(req->counts); i++)
		tz_args[i].handle = SMCINVOKE_TZ_OBJ_NULL;

	return 0;
}

static int marshal_out_invoke_req(const struct smcinvoke_shm *in,
				  const struct smcinvoke_cmd_req *req,
				  union smcinvoke_arg *args,
				  struct smcinvoke_pending_fd *pending)
{
	const struct smcinvoke_msg_hdr *header = in->vaddr;
	const union smcinvoke_tz_args *wire = (const void *)(header + 1);
	size_t first = OBJECT_COUNTS_INDEX_OO(req->counts);
	size_t total = OBJECT_COUNTS_TOTAL(req->counts);
	size_t i;
	int ret = 0;

	/* Record all valid references before copying anything that could fail. */
	for (i = first; i < total; i++) {
		struct smcinvoke_pending_fd *entry = &pending[i - first];
		struct smcinvoke_file_data *ctx = entry->file->private_data;

		if (wire[i].handle <= 1) {
			ret = -EINVAL;
			continue;
		}
		ctx->tzhandle = wire[i].handle;
		args[i].o.fd = entry->fd;
	}
	if (ret)
		return ret;

	for (i = OBJECT_COUNTS_INDEX_BO(req->counts);
	     i < OBJECT_COUNTS_INDEX_OI(req->counts); i++) {
		size_t offset = wire[i].b.offset, len = wire[i].b.size;

		if (offset > in->size || len > in->size - offset ||
		    len > args[i].b.size)
			return -EINVAL;
		if (len && copy_to_user(u64_to_user_ptr(args[i].b.addr),
					in->vaddr + offset, len))
			return -EFAULT;
		args[i].b.size = len;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* ioctl implementations                                              */
/* ------------------------------------------------------------------ */

static long process_invoke_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	long ret = -1;
	struct smcinvoke_cmd_req req = {0};
	struct smcinvoke_file_data *tzobj = filp->private_data;
	union smcinvoke_arg *args_buf = NULL;
	struct smcinvoke_shm in_shm = {0}, out_shm = {0};
	struct smcinvoke_pending_fd pending[OBJECT_COUNTS_MAX_OO];
	struct file *pins[OBJECT_COUNTS_MAX_OI] = {};
	const char *stage = "validate";
	size_t nr_pending = 0, inmsg_size, nr_args, i;

	if (_IOC_SIZE(cmd) != sizeof(req)) {
		pr_err("command size for invoke req is invalid\n");
		return -EINVAL;
	}

	if (tzobj->context_type != SMCINVOKE_OBJ_TYPE_TZ_OBJ) {
		pr_err("invalid context_type %u\n", tzobj->context_type);
		return -EPERM;
	}

	ret = copy_from_user(&req, (void __user *)arg, sizeof(req));
	if (ret) {
		pr_err("copying invoke req failed\n");
		return -EFAULT;
	}

	if ((req.counts & ~0xffffU) || req.argsize != sizeof(union smcinvoke_arg)) {
		pr_err("arguments size for invoke req is invalid\n");
		return -EINVAL;
	}

	nr_args = OBJECT_COUNTS_NUM_buffers(req.counts) +
		  OBJECT_COUNTS_NUM_objects(req.counts);

	if (nr_args) {
		args_buf = kcalloc(nr_args, req.argsize, GFP_KERNEL);
		if (!args_buf)
			return -ENOMEM;

		ret = copy_from_user(args_buf, u64_to_user_ptr(req.args),
				     nr_args * req.argsize);
		if (ret) {
			ret = -EFAULT;
			goto out;
		}
	}

	/* Userspace must register through a real vendor credential callback.
	 * In particular, NULL credentials are reserved for the kernel.
	 * Object lifetime is owned by the file, never by raw userspace ops.
	 */
	if (tzobj->tzhandle == SMCINVOKE_TZ_ROOT_OBJ &&
	    (req.op != 5 || req.counts != 0x1100 ||
	     !UHANDLE_IS_CB_OBJ(args_buf[0].o.fd))) {
		ret = -EPERM;
		goto out;
	}
	if ((req.op & 0xffff) >= 0xfffe) {
		ret = -EPERM;
		goto out;
	}
	ret = compute_in_msg_size(&req, args_buf, &inmsg_size);
	if (ret)
		goto out;
	stage = "alloc-in";
	ret = smcinvoke_alloc_shm(&in_shm, inmsg_size);
	if (ret)
		goto out;
	stage = "alloc-out";
	ret = smcinvoke_alloc_shm(&out_shm, SMCINVOKE_OUT_BUF_SIZE);
	if (ret)
		goto out;
	stage = "marshal-in";
	ret = marshal_in_invoke_req(&req, args_buf, tzobj->tzhandle,
				    in_shm.vaddr, in_shm.size, pins);
	if (ret)
		goto out;
	while (nr_pending < OBJECT_COUNTS_NUM_OO(req.counts)) {
		ret = prepare_object_fd(&pending[nr_pending],
					SMCINVOKE_OBJ_TYPE_TZ_OBJ, SMCINVOKE_TZ_OBJ_NULL);
		if (ret)
			goto out;
		nr_pending++;
	}

	stage = "scm";
	ret = smcinvoke_scm_call(&in_shm, &out_shm, &req.result);
	if (ret)
		goto out;

	/*
	 * Diagnostic: dump what QTEE wrote back into the shared input buffer.
	 * Some TZ builds answer with status 0 but leave the object handle in a
	 * slot the driver does not read, which surfaces as -EINVAL downstream.
	 */
	{
		const u32 *w = in_shm.vaddr;

		pr_info("inq: cxt=%08x op=%08x counts=%08x a0=%08x a1=%08x a2=%08x a3=%08x\n",
			w[0], w[1], w[2], w[3], w[4], w[5], w[6]);
		pr_info("inq2: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14]);
		pr_info("inq: tz result=%d\n", req.result);
		{
			const u32 *o = out_shm.vaddr;

			pr_info("outq: %08x %08x %08x %08x %08x %08x\n",
				o[0], o[1], o[2], o[3], o[4], o[5]);
		}
	}

	/* QTEE updates the original message. out_shm is for callbacks only. */
	stage = "marshal-out";
	if (!req.result) {
		ret = marshal_out_invoke_req(&in_shm, &req, args_buf, pending);
		if (ret)
			goto out;
		if (nr_args && copy_to_user(u64_to_user_ptr(req.args), args_buf,
					    nr_args * req.argsize)) {
			ret = -EFAULT;
			goto out;
		}
	}

	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		ret = -EFAULT;

out:
	if (ret)
		pr_warn_ratelimited("stage=%s op=%u errno=%ld\n", stage, req.op, ret);
	else if (req.result)
		pr_info_ratelimited("stage=service op=%u result=%d\n", req.op, req.result);
	for (i = 0; i < ARRAY_SIZE(pins); i++)
		if (pins[i])
			fput(pins[i]);
	for (i = 0; i < nr_pending; i++) {
		if (!ret && !req.result) {
			fd_install(pending[i].fd, pending[i].file);
		} else {
			put_unused_fd(pending[i].fd);
			fput(pending[i].file);
		}
	}

	smcinvoke_free_shm(&in_shm);
	smcinvoke_free_shm(&out_shm);
	kfree(args_buf);
	return ret;
}

static long process_server_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	struct smcinvoke_server server_req = {0};
	struct smcinvoke_server_info *server_info = NULL;
	struct smcinvoke_pending_fd server;
	int ret;

	if (_IOC_SIZE(cmd) != sizeof(server_req)) {
		pr_err("invalid command size received for server request\n");
		return -EINVAL;
	}

	ret = copy_from_user(&server_req, (void __user *)arg,
			     sizeof(server_req));
	if (ret) {
		pr_err("copying server request from user failed\n");
		return -EFAULT;
	}

	server_info = kzalloc(sizeof(*server_info), GFP_KERNEL);
	if (!server_info)
		return -ENOMEM;

	kref_init(&server_info->refs);
	server_info->cb_buf_size = server_req.cb_buf_size;
	server_info->next_txn_id = 0;
	INIT_LIST_HEAD(&server_info->reqs);
	init_waitqueue_head(&server_info->req_wq);
	init_waitqueue_head(&server_info->rsp_wq);

	mutex_lock(&g_smcinvoke_lock);
	if (g_next_server_id > U16_MAX) {
		mutex_unlock(&g_smcinvoke_lock);
		kfree(server_info);
		return -ENOSPC;
	}
	server_info->server_id = g_next_server_id++;
	list_add_tail(&server_info->node, &g_servers);
	mutex_unlock(&g_smcinvoke_lock);

	ret = prepare_object_fd(&server, SMCINVOKE_OBJ_TYPE_SERVER,
				server_info->server_id);
	if (ret) {
		mutex_lock(&g_smcinvoke_lock);
		list_del(&server_info->node);
		mutex_unlock(&g_smcinvoke_lock);
		kfree(server_info);
		return ret;
	}

	/* server fd handed back as the ioctl return value */
	fd_install(server.fd, server.file);
	return server.fd;
}

static long process_accept_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	struct smcinvoke_file_data *server_obj = filp->private_data;
	struct smcinvoke_server_info *srv;
	struct smcinvoke_cb_txn *txn = NULL;
	struct smcinvoke_accept user_args = {0};
	u64 ubuf;
	u32 ulen, argsize;

	if (_IOC_SIZE(cmd) != sizeof(user_args)) {
		pr_err("command size invalid for accept request\n");
		return -EINVAL;
	}

	if (copy_from_user(&user_args, (void __user *)arg,
			   sizeof(user_args))) {
		pr_err("copying accept request from user failed\n");
		return -EFAULT;
	}

	if (user_args.argsize != sizeof(union smcinvoke_arg)) {
		pr_err("arguments size is invalid for accept thread\n");
		return -EINVAL;
	}

	/* ACCEPT is only served on server objects */
	if (server_obj->context_type != SMCINVOKE_OBJ_TYPE_SERVER) {
		pr_err("invalid object type received for accept req\n");
		return -EPERM;
	}

	mutex_lock(&g_smcinvoke_lock);
	srv = find_server_locked(server_obj->server_id);
	if (!srv) {
		mutex_unlock(&g_smcinvoke_lock);
		return -EINVAL;
	}
	mutex_unlock(&g_smcinvoke_lock);

	if (!user_args.buf_addr || !user_args.buf_len || user_args.buf_len > U32_MAX)
		return -EINVAL;
	ubuf = user_args.buf_addr;
	ulen = user_args.buf_len;
	argsize = user_args.argsize;

	if (!user_args.has_resp) {
		struct smcinvoke_tzcb_req *r;
		struct smcinvoke_cb_txn *candidate;
		int err;

		if (!ubuf || !ulen)
			return -EINVAL;
		/* A taken or completed entry must not wake another worker. */
		for (;;) {
			err = wait_event_interruptible(srv->req_wq,
					READ_ONCE(srv->queued) || READ_ONCE(srv->defunct));
			if (err)
				return err;
			mutex_lock(&g_smcinvoke_lock);
			if (srv->defunct) {
				mutex_unlock(&g_smcinvoke_lock);
				return -ENODEV;
			}
			list_for_each_entry(candidate, &srv->reqs, node) {
				if (candidate->state == CB_TXN_QUEUED) {
					txn = candidate;
					break;
				}
			}
			if (txn)
				break;
			mutex_unlock(&g_smcinvoke_lock);
		}

		r = txn->req;
		err = tzcb_to_user(r, txn->req_len, ubuf, ulen);
		if (!err) {
			user_args = (struct smcinvoke_accept) {
				.argsize = argsize,
				.txn_id = txn->txn_id,
				.cbobj_id = -2 - (s64)TZHANDLE_GET_OBJID(r->hdr.tzhandle),
				.result = r->result,
				.op = r->hdr.op,
				.counts = r->hdr.counts,
				.buf_len = txn->req_len,
				.buf_addr = ubuf,
			};
			if (copy_to_user((void __user *)arg, &user_args, sizeof(user_args)))
				err = -EFAULT;
		}
		if (!err) {
			txn->state = CB_TXN_TAKEN;
			WRITE_ONCE(srv->queued, srv->queued - 1);
		}
		mutex_unlock(&g_smcinvoke_lock);
		return err;
	}

	/* has_resp: the userspace answer to an earlier request. */
	mutex_lock(&g_smcinvoke_lock);
	list_for_each_entry(txn, &srv->reqs, node) {
		if (txn->txn_id == user_args.txn_id)
			break;
	}
	if (&txn->node == &srv->reqs) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_err("accept: no txn %llu\n", user_args.txn_id);
		return -EINVAL;
	}
	/*
	 * Only the thread that was handed this request may answer it.  The
	 * library retries has_resp with a stale txn_id, and every extra pass
	 * re-marshals the buffer from a buffer that no longer holds the answer
	 * - which is what turned the second callback's payload into garbage.
	 */
	if (txn->state != CB_TXN_TAKEN) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_debug("accept: txn %llu already answered, ignoring\n",
			user_args.txn_id);
		return 0;
	}
	if (ubuf && ulen) {
		if (tzcb_from_user(txn->req, txn->req_len, ubuf, ulen,
				   user_args.result)) {
			mutex_unlock(&g_smcinvoke_lock);
			pr_err("accept: marshalling the answer failed\n");
			return -EFAULT;
		}
	}
	WRITE_ONCE(txn->state, CB_TXN_DONE);
	mutex_unlock(&g_smcinvoke_lock);

	wake_up_interruptible_all(&srv->rsp_wq);
	pr_debug("accept: txn=%llu answered\n", user_args.txn_id);
	return 0;
}

static long smcinvoke_ioctl(struct file *filp, unsigned int cmd,
			    unsigned long arg)
{
	long ret;

	switch (cmd) {
	case SMCINVOKE_IOCTL_INVOKE_REQ:	/* 0xc0209801 */
		ret = process_invoke_req(filp, cmd, arg);
		break;
	case SMCINVOKE_IOCTL_ACCEPT_REQ:	/* 0xc0389802 */
		ret = process_accept_req(filp, cmd, arg);
		break;
	case SMCINVOKE_IOCTL_SERVER_REQ:	/* 0xc0109803 */
		ret = process_server_req(filp, cmd, arg);
		break;
	default:
		ret = -ENOIOCTLCMD;
		break;
	}

	return ret;
}

/* ------------------------------------------------------------------ */
/* File operations                                                     */
/* ------------------------------------------------------------------ */

static int smcinvoke_open(struct inode *nodp, struct file *filp)
{
	struct smcinvoke_file_data *tzcxt;

	tzcxt = kzalloc(sizeof(*tzcxt), GFP_KERNEL);
	if (!tzcxt)
		return -ENOMEM;

	tzcxt->tzhandle = SMCINVOKE_TZ_ROOT_OBJ;
	tzcxt->context_type = SMCINVOKE_OBJ_TYPE_TZ_OBJ;
	filp->private_data = tzcxt;

	return 0;
}

static void smcinvoke_release_tz_object(struct smcinvoke_shm *in_shm,
					 struct smcinvoke_shm *out_shm,
					 u32 tzhandle)
{
	s32 result;

	/* OBJECT_OP_RELEASE (0xFFFF) against the dying tz handle */
	*(struct smcinvoke_msg_hdr *)in_shm->vaddr = (struct smcinvoke_msg_hdr){
		tzhandle, OBJECT_OP_RELEASE, 0};

	smcinvoke_scm_call(in_shm, out_shm, &result);
}

static int smcinvoke_release(struct inode *nodp, struct file *filp)
{
	struct smcinvoke_file_data *file_data = filp->private_data;
	struct smcinvoke_shm in_shm = {0}, out_shm = {0};

	if (!file_data)
		return 0;

	/* Empty reservations and the root have no remote reference to drop. */
	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ &&
	    file_data->tzhandle <= SMCINVOKE_TZ_ROOT_OBJ)
		goto out;

	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_SERVER) {
		struct smcinvoke_server_info *srv;

		mutex_lock(&g_smcinvoke_lock);
		srv = find_server_locked(file_data->server_id);
		if (srv) {
			WRITE_ONCE(srv->defunct, true);
			list_del(&srv->node);
			wake_up_interruptible_all(&srv->req_wq);
			wake_up_interruptible_all(&srv->rsp_wq);
		}
		mutex_unlock(&g_smcinvoke_lock);
		if (srv)
			kref_put(&srv->refs, free_server);
		goto out;
	}

	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ) {
		if (smcinvoke_alloc_shm(&in_shm, SMCINVOKE_TZ_MIN_BUF_SIZE))
			goto out;

		if (smcinvoke_alloc_shm(&out_shm, SMCINVOKE_TZ_MIN_BUF_SIZE)) {
			smcinvoke_free_shm(&in_shm);
			goto out;
		}

		smcinvoke_release_tz_object(&in_shm, &out_shm,
					     file_data->tzhandle);
		smcinvoke_free_shm(&in_shm);
		smcinvoke_free_shm(&out_shm);
	}

out:
	kfree(file_data);
	filp->private_data = NULL;
	return 0;
}

static const struct file_operations g_smcinvoke_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= smcinvoke_ioctl,
	.compat_ioctl	= smcinvoke_ioctl,
	.open		= smcinvoke_open,
	.release	= smcinvoke_release,
};

/* ------------------------------------------------------------------ */
/* Device registration (misc: no DT node needed)                      */
/* ------------------------------------------------------------------ */

static int smcinvoke_init(void)
{
	if (!of_machine_is_compatible("xiaomi,piano") || !qcom_scm_get_tzmem_pool())
		return -ENODEV;

	/* The SCM core owns SHM bridge activation. No eager pool reservation. */
	return misc_register(&smcinvoke_misc);
}

static void smcinvoke_exit(void)
{
	misc_deregister(&smcinvoke_misc);
	mutex_lock(&g_smcinvoke_lock);
	while (!list_empty(&g_servers)) {
		struct smcinvoke_server_info *srv;

		srv = list_first_entry(&g_servers,
				       struct smcinvoke_server_info, node);
		list_del(&srv->node);
		kfree(srv);
	}
	mutex_unlock(&g_smcinvoke_lock);
}

module_init(smcinvoke_init);
module_exit(smcinvoke_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("Qualcomm SMC Invoke driver (minimal smcinvoke port)");
MODULE_AUTHOR("piano-kali");
