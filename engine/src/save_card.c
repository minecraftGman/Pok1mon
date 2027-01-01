/* The save is an ordinary four-block memory card file, accessed through the BIOS:
 *
 *   frame 0   title frame ("SC"), as every PS1 save has
 *   frame 1   icon
 *   frame 2   SaveInfo
 *   frame 3-  cartridge RAM from offset SRAM_FIRST on, one 128-byte frame per sector
 *
 * Red and Blue use the start of RAM bank 0 as scratch space for decompressing pictures.
 * Leaving that out is what makes 32 KiB plus headers fit in four blocks, and also keeps
 * every battle from counting as a change worth saving. */
#include "save_card.h"

#include <psxapi.h>
#include <string.h>

#include "spu_out.h"
#include "video.h"

#define FRAME       128
#define FILE_BLOCKS 4
#define INFO_FRAME  2
#define DATA_FRAME  3

#define SRAM_SECTORS (GB_SRAM_SIZE / GB_SRAM_SECTOR)
#define SRAM_FIRST   11 /* sector holding $A580; the scratch buffers end before it */

/* BIOS open() flags */
#define F_READ    0x0001
#define F_WRITE   0x0002
#define F_CREATE  0x0200
#define F_ASYNC   0x8000

#define QUIET_FRAMES  20      /* no writes for this long: the game is done saving */
#define TIMEOUT       180     /* give up on a card operation after three seconds */
#define RETRY_FRAMES  (60 * 10)
#define ATTEMPTS      4       /* per write */
#define MAX_RUN       16      /* sectors per write */

typedef struct {
	char     magic[8];
	uint32_t id;           /* tells one save from another */
	uint8_t  used[32];     /* one bit per sector ever written; the rest are zero */
	uint8_t  reserved[FRAME - 48];
	uint32_t checksum;     /* of everything above */
} SaveInfo;

_Static_assert(sizeof(SaveInfo) == FRAME, "SaveInfo must fill one memory card frame");

static const char magic[8] = {'P', 'K', 'M', 'N', 'P', 'S', '1', '\1'};

static char       path[32]; /* "bu00:BASLUS-99901RED" */
static GbVersion  game_version;
static SaveInfo   info __attribute__((aligned(4)));
static uint8_t    frame[FRAME] __attribute__((aligned(4)));
static int        have_save; /* `info` describes the save being played */
static int        fd = -1;

/* ---- BIOS events ---- */

enum { DONE, FAILED, TIMED_OUT, NEW_CARD, EVENTS };
static const uint32_t event_spec[EVENTS] = {EvSpIOE, EvSpERROR, EvSpTIMOUT, EvSpNEW};

/* File operations and _card_info/_card_load report through SwCARD events, which wait to be
 * polled. _card_read/_card_write use HwCARD events, and the BIOS withdraws those again at
 * the next vertical blank, so a handler has to catch them. */
typedef enum { FILE_EVENTS, CARD_EVENTS } EventSource;
static int file_event[EVENTS];
/* Large enough to stay out of the $gp-relative area: BIOS callbacks may not have our $gp. */
static volatile int card_event[EVENTS];

static void card_done(void)      { card_event[DONE] = 1; }
static void card_failed(void)    { card_event[FAILED] = 1; }
static void card_timed_out(void) { card_event[TIMED_OUT] = 1; }
static void card_new(void)       { card_event[NEW_CARD] = 1; }

static void open_events(void) {
	static void (*const handler[EVENTS])(void) = {card_done, card_failed, card_timed_out, card_new};
	int i;
	EnterCriticalSection();
	for (i = 0; i < EVENTS; i++) {
		file_event[i] = OpenEvent(SwCARD, event_spec[i], EvMdNOINTR, 0);
		EnableEvent(file_event[i]);
		EnableEvent(OpenEvent(HwCARD, event_spec[i], EvMdINTR, handler[i]));
	}
	ExitCriticalSection();
}

static int poll_event(EventSource source) {
	int i;
	for (i = 0; i < EVENTS; i++)
		if (source == CARD_EVENTS ? card_event[i] : TestEvent(file_event[i])) return i;
	return -1;
}

static void clear_events(void) {
	int i;
	for (i = 0; i < EVENTS; i++) {
		TestEvent(file_event[i]);
		card_event[i] = 0;
	}
}

static int wait_event(EventSource source) {
	unsigned start = video_frames_due();
	for (;;) {
		int e = poll_event(source);
		if (e >= 0) return e;
		if (video_frames_due() - start > TIMEOUT) return TIMED_OUT;
	}
}

/* ---- File contents ---- */

static uint32_t info_checksum(void) {
	const uint32_t *w = (const uint32_t *)&info;
	uint32_t sum = 0x1998;
	unsigned i;
	for (i = 0; i < FRAME / 4 - 1; i++) sum = ((sum << 5) | (sum >> 27)) ^ w[i];
	return sum;
}

/* The card manager shows titles in full-width Shift-JIS. */
static void put_title(uint8_t *out, const char *s) {
	for (; *s; s++) {
		unsigned c = (uint8_t)*s, code = 0x8140; /* space */
		if (c >= '0' && c <= '9') code = 0x824F + (c - '0');
		else if (c >= 'A' && c <= 'Z') code = 0x8260 + (c - 'A');
		else if (c >= 'a' && c <= 'z') code = 0x8281 + (c - 'a');
		*out++ = (uint8_t)(code >> 8);
		*out++ = (uint8_t)code;
	}
}

static void make_title_frame(void) {
	uint16_t *clut = (uint16_t *)(frame + 0x60);
	int red = game_version == GB_VERSION_RED;
	memset(frame, 0, FRAME);
	frame[0] = 'S';
	frame[1] = 'C';
	frame[2] = 0x11; /* one icon image */
	frame[3] = FILE_BLOCKS;
	put_title(frame + 4, red ? "Pokemon Red" : "Pokemon Blue");
	clut[1] = 0x1084;                   /* outline */
	clut[2] = red ? 0x14B8 : 0x60C5;    /* shell */
	clut[3] = 0x6739;                   /* label */
	clut[4] = red ? 0x0C6E : 0x3C63;    /* shaded edge */
}

/* A game cartridge. */
static void make_icon_frame(void) {
	static const char rows[16][17] = {
		"................", "..111111111111..", "..122222222241..", "..121212121241..",
		"..122222222241..", "..123333333241..", "..123333333241..", "..123111133241..",
		"..123333333241..", "..123111333241..", "..123333333241..", "..122222222241..",
		"..122211222241..", "..122221222241..", "..111111111111..", "................"
	};
	int x, y;
	memset(frame, 0, FRAME);
	for (y = 0; y < 16; y++)
		for (x = 0; x < 16; x++) {
			char c = rows[y][x];
			if (c != '.') frame[y * 8 + x / 2] |= (uint8_t)((c - '0') << ((x & 1) * 4));
		}
}

/* ---- Blocking operations, for start-up and for a card that was just inserted ---- */

static int write_frame(int file, int index, const void *data) {
	return lseek(file, (uint32_t)index * FRAME, SEEK_SET) >= 0 &&
		write(file, data, FRAME) == FRAME;
}

static int read_frame(int file, int index, void *data) {
	return lseek(file, (uint32_t)index * FRAME, SEEK_SET) >= 0 &&
		read(file, data, FRAME) == FRAME;
}

static int read_card(int index) {
	clear_events();
	_card_read(0, index, frame);
	return wait_event(CARD_EVENTS) == DONE;
}

/* Is there a formatted card? Never let the BIOS decide this by itself: it can be set to
 * format whatever it does not recognise. */
static SaveStatus probe_card(void) {
	int e;
	clear_events();
	_card_info(0);
	e = wait_event(FILE_EVENTS);
	if (e == NEW_CARD) {
		/* Any write clears the card's "just inserted" flag; frame 63 is reserved for
		 * it. This is what _card_clear() does, but some versions of OpenBIOS, which
		 * emulators ship, halt on that call. */
		memset(frame, 0, FRAME);
		clear_events();
		_new_card();
		_card_write(0, 63, frame);
		wait_event(CARD_EVENTS);
	} else if (e == TIMED_OUT) {
		return SAVE_NO_CARD;
	} else if (e == FAILED) {
		return SAVE_IO_ERROR;
	}
	if (!read_card(0)) return SAVE_IO_ERROR;
	if (frame[0] != 'M' || frame[1] != 'C') return SAVE_UNFORMATTED;
	/* The BIOS remembers the card's directory, and trusts it. Without this it could
	 * write according to the directory of a card that is no longer there. */
	clear_events();
	_card_load(0);
	return wait_event(FILE_EVENTS) == DONE ? SAVE_NEW : SAVE_IO_ERROR;
}

/* Could a new save be created? */
static SaveStatus check_space(void) {
	int i, unused = 0;
	for (i = 1; i <= 15; i++) {
		if (!read_card(i)) return SAVE_IO_ERROR;
		if ((frame[0] & 0xF0) == 0xA0) unused++;
	}
	return unused >= FILE_BLOCKS ? SAVE_NEW : SAVE_CARD_FULL;
}

static SaveStatus create_file(void) {
	int file, ok;
	SaveStatus s = check_space();
	if (s != SAVE_NEW) return s;
	file = open(path, F_CREATE | FILE_BLOCKS << 16);
	if (file < 0) return SAVE_IO_ERROR;
	close(file);
	file = open(path, F_WRITE);
	if (file < 0) return SAVE_IO_ERROR;

	memset(&info, 0, sizeof(info));
	memcpy(info.magic, magic, sizeof(magic));
	info.id = video_frames_due() * 2654435761u ^ (uint32_t)TIMER_VALUE(1) << 16 ^ (uint32_t)TIMER_VALUE(0);
	info.checksum = info_checksum();
	make_title_frame();
	ok = write_frame(file, 0, frame);
	make_icon_frame();
	ok = ok && write_frame(file, 1, frame);
	ok = ok && write_frame(file, INFO_FRAME, &info);
	close(file);
	if (!ok) {
		erase(path);
		return SAVE_IO_ERROR;
	}
	return SAVE_NEW;
}

/* Reads the info frame of the card's file into `frame`. */
static SaveStatus read_info(int file) {
	SaveInfo mine = info;
	int ok = read_frame(file, INFO_FRAME, &info);
	int valid = ok && !memcmp(info.magic, magic, sizeof(magic)) && info.checksum == info_checksum();
	memcpy(frame, &info, FRAME);
	info = mine;
	return !ok ? SAVE_IO_ERROR : (valid ? SAVE_LOADED : SAVE_BAD_FILE);
}

/* Make `fd` ready for background writes to the save being played, creating the file if
 * the card has none. */
static SaveStatus attach(GbEmu *gb) {
	SaveStatus s = probe_card();
	int file, i;
	if (fd >= 0) close(fd);
	fd = -1;
	if (s != SAVE_NEW) return s;

	file = open(path, F_READ);
	if (file >= 0) {
		s = read_info(file);
		close(file);
		if (s != SAVE_LOADED) return s;
		/* Do not write this game over a different save that was never loaded. */
		if (!have_save || ((SaveInfo *)frame)->id != info.id) return SAVE_CONFLICT;
		memcpy(&info, frame, FRAME);
	} else {
		s = create_file();
		if (s != SAVE_NEW) return s;
		have_save = 1;
		/* The new file is empty, so everything in memory has to go into it. */
		for (i = SRAM_FIRST * GB_SRAM_SECTOR; i < (int)GB_SRAM_SIZE; i++)
			if (gb->sram[i]) gb->sram_dirty[i / (int)GB_SRAM_SECTOR] = 1;
	}
	fd = open(path, F_WRITE | F_ASYNC);
	return fd >= 0 ? SAVE_LOADED : SAVE_IO_ERROR;
}

/* ---- Background work ---- */

static enum { IDLE, CHECKING, WRITING, LOADING } state;
static uint32_t seen_writes;
static int      quiet, elapsed, retry, notice_time;
static uint8_t  outgoing[MAX_RUN * FRAME] __attribute__((aligned(4)));
static int      sector;     /* first one being written; SRAM_SECTORS for the info frame */
static int      run;        /* how many */
static int      attempts;
static int      info_dirty;
static const char *notice;

static GbEmu *machine; /* for finish_loading, which the core calls */

static void show(const char *text, int frames) {
	notice = text;
	notice_time = frames;
}

static int next_dirty(const GbEmu *gb) {
	int i;
	for (i = SRAM_FIRST; i < (int)SRAM_SECTORS; i++)
		if (gb->sram_dirty[i]) return i;
	return -1;
}

static void fail(GbEmu *gb, SaveStatus s) {
	/* What was in flight did not make it. */
	if (state == WRITING) {
		if (sector < (int)SRAM_SECTORS) memset(gb->sram_dirty + sector, 1, (size_t)run);
		else info_dirty = 1;
	}
	if (fd >= 0) close(fd);
	fd = -1;
	state = IDLE;
	retry = RETRY_FRAMES;
	switch (s) {
	case SAVE_NO_CARD:     show("NOT SAVED: NO MEMORY CARD", 240); break;
	case SAVE_UNFORMATTED: show("NOT SAVED: UNFORMATTED CARD", 240); break;
	case SAVE_CARD_FULL:   show("NOT SAVED: CARD IS FULL", 240); break;
	case SAVE_CONFLICT:    show("NOT SAVED: OTHER SAVE ON CARD", 240); break;
	case SAVE_BAD_FILE:    show("NOT SAVED: DAMAGED FILE", 240); break;
	default:               show("NOT SAVED: CARD ERROR", 240); break;
	}
}

static void start_write(GbEmu *gb) {
	int index = sector < (int)SRAM_SECTORS ? DATA_FRAME + sector - SRAM_FIRST : INFO_FRAME;
	state = WRITING;
	elapsed = 0;
	clear_events();
	if (lseek(fd, (uint32_t)index * FRAME, SEEK_SET) < 0 || write(fd, outgoing, (size_t)run * FRAME) < 0)
		fail(gb, SAVE_IO_ERROR);
}

/* Start writing the next run of changed sectors, or the info frame after the last. */
static void write_next(GbEmu *gb) {
	sector = next_dirty(gb);
	run = 1;
	if (sector >= 0) {
		int i;
		while (run < MAX_RUN && sector + run < (int)SRAM_SECTORS && gb->sram_dirty[sector + run]) run++;
		memcpy(outgoing, gb->sram + sector * GB_SRAM_SECTOR, (size_t)run * FRAME);
		memset(gb->sram_dirty + sector, 0, (size_t)run);
		for (i = sector; i < sector + run; i++) {
			if (info.used[i >> 3] & (1 << (i & 7))) continue;
			info.used[i >> 3] |= (uint8_t)(1 << (i & 7));
			info_dirty = 1;
		}
	} else if (info_dirty) {
		info.checksum = info_checksum();
		memcpy(outgoing, &info, FRAME);
		info_dirty = 0;
		sector = SRAM_SECTORS;
	} else {
		state = IDLE;
		show("SAVED", 90);
		return;
	}
	attempts = ATTEMPTS;
	start_write(gb);
}

/* ---- Reading the save ---- */

/* The steps that wait for the card; each starts when the one before has finished. */
static enum { L_INFO, L_ACK, L_FORMAT, L_DIRECTORY, L_HEADER, L_DATA, L_SPACE } step;
static int unused_blocks;

static void loaded(GbEmu *gb, SaveStatus s) {
	state = IDLE;
	gb->before_sram = 0;
	seen_writes = gb->sram_writes;
	if (s == SAVE_LOADED || s == SAVE_NEW) return;
	if (fd >= 0) close(fd);
	fd = -1;
	if (s == SAVE_IO_ERROR || s == SAVE_BAD_FILE) {
		/* Better no save than half of one. */
		memset(gb->sram + SRAM_FIRST * GB_SRAM_SECTOR, 0, GB_SRAM_SIZE - SRAM_FIRST * GB_SRAM_SECTOR);
		have_save = 0;
	}
	switch (s) {
	case SAVE_NO_CARD:     show("NO MEMORY CARD: CANNOT SAVE", 300); break;
	case SAVE_UNFORMATTED: show("CARD NOT FORMATTED: CANNOT SAVE", 300); break;
	case SAVE_CARD_FULL:   show("CARD FULL: SAVING NEEDS 4 BLOCKS", 300); break;
	case SAVE_BAD_FILE:    show("SAVE FILE IS DAMAGED", 300); break;
	default:               show("CANNOT READ MEMORY CARD", 300); break;
	}
}

static void begin_step(int next) {
	step = next;
	elapsed = 0;
	clear_events();
}

static int read_file(int index, void *data, int frames) {
	return lseek(fd, (uint32_t)index * FRAME, SEEK_SET) >= 0 && read(fd, data, (size_t)frames * FRAME) >= 0;
}

/* Read the next run of sectors the save has. */
static void load_next(GbEmu *gb) {
	int i = sector + run;
#define USED(n) (info.used[(n) >> 3] & (1 << ((n) & 7)))
	while (i < (int)SRAM_SECTORS && !USED(i)) i++;
	if (i >= (int)SRAM_SECTORS) {
		have_save = 1;
		loaded(gb, SAVE_LOADED);
		return;
	}
	sector = i;
	for (run = 1; run < MAX_RUN && i + run < (int)SRAM_SECTORS && USED(i + run);) run++;
#undef USED
	begin_step(L_DATA);
	if (!read_file(DATA_FRAME + sector - SRAM_FIRST, outgoing, run)) loaded(gb, SAVE_IO_ERROR);
}

static void load_step(GbEmu *gb) {
	int e = poll_event(step == L_INFO || (step >= L_DIRECTORY && step <= L_DATA) ? FILE_EVENTS : CARD_EVENTS);
	if (e < 0 && ++elapsed < TIMEOUT) return;

	/* A new card reports itself once, whatever it is asked first. */
	if (step == L_INFO && e == NEW_CARD) {
		begin_step(L_ACK);
		memset(frame, 0, FRAME);
		_new_card();
		_card_write(0, 63, frame);
		return;
	}
	if (e != DONE && step != L_ACK) {
		loaded(gb, step == L_INFO && e != FAILED ? SAVE_NO_CARD : SAVE_IO_ERROR);
		return;
	}
	switch (step) {
	case L_INFO:
	case L_ACK:
		begin_step(L_FORMAT);
		_card_read(0, 0, frame);
		break;
	case L_FORMAT:
		if (frame[0] != 'M' || frame[1] != 'C') {
			loaded(gb, SAVE_UNFORMATTED);
			break;
		}
		begin_step(L_DIRECTORY);
		_card_load(0);
		break;
	case L_DIRECTORY:
		/* With the directory in memory, an asynchronous open() returns at once. */
		fd = open(path, F_READ | F_WRITE | F_ASYNC);
		if (fd < 0) {
			unused_blocks = 0;
			sector = 1;
			begin_step(L_SPACE);
			_card_read(0, 1, frame);
			break;
		}
		begin_step(L_HEADER);
		if (!read_file(INFO_FRAME, &info, 1)) loaded(gb, SAVE_IO_ERROR);
		break;
	case L_HEADER:
		if (memcmp(info.magic, magic, sizeof(magic)) || info.checksum != info_checksum()) {
			loaded(gb, SAVE_BAD_FILE);
			break;
		}
		sector = SRAM_FIRST;
		run = 0;
		load_next(gb);
		break;
	case L_DATA:
		memcpy(gb->sram + sector * GB_SRAM_SECTOR, outgoing, (size_t)run * FRAME);
		load_next(gb);
		break;
	case L_SPACE: /* no save yet: would there be room for one? */
		if ((frame[0] & 0xF0) == 0xA0) unused_blocks++;
		if (unused_blocks >= FILE_BLOCKS || ++sector > 15) {
			loaded(gb, unused_blocks >= FILE_BLOCKS ? SAVE_NEW : SAVE_CARD_FULL);
			break;
		}
		begin_step(L_SPACE);
		_card_read(0, sector, frame);
		break;
	}
}

static void finish_loading(void) {
	unsigned last = video_frames_due();
	spu_out_mute();
	while (state == LOADING) {
		load_step(machine);
		/* The time limits count frames. */
		while (state == LOADING && video_frames_due() == last) __asm__ volatile("");
		last = video_frames_due();
	}
}

void save_init(GbEmu *gb, GbVersion version) {
	game_version = version;
	strcpy(path, version == GB_VERSION_RED ? "bu00:BASLUS-99901RED" : "bu00:BASLUS-99902BLUE");
	open_events();
	InitCARD(1);
	StartCARD();
	_bu_init();
	ChangeClearPAD(0); /* the SDK acknowledges vertical blanks, not the BIOS */

	machine = gb;
	gb->before_sram = finish_loading;
	state = LOADING;
	begin_step(L_INFO);
	_card_info(0);
}

const char *save_update(GbEmu *gb) {
	int e;
	if (notice_time && !--notice_time) notice = 0;
	if (retry) retry--;

	switch (state) {
	case LOADING:
		load_step(gb);
		break;
	case IDLE:
		if (gb->sram_writes != seen_writes) {
			seen_writes = gb->sram_writes;
			quiet = 0;
		} else if (quiet < QUIET_FRAMES) {
			quiet++;
		} else if (!retry && !gb->ram_enabled && (info_dirty || next_dirty(gb) >= 0)) {
			/* Is it still the same card? */
			clear_events();
			_card_info(0);
			state = CHECKING;
			elapsed = 0;
			show("SAVING...", 0);
		}
		break;
	case CHECKING:
		e = poll_event(FILE_EVENTS);
		if (e < 0 && ++elapsed < TIMEOUT) break;
		if (e != DONE || fd < 0) {
			SaveStatus s;
			/* This stops the game for a second or two. */
			spu_out_mute();
			s = attach(gb);
			if (s != SAVE_LOADED) {
				fail(gb, s);
				break;
			}
		}
		write_next(gb);
		break;
	case WRITING:
		e = poll_event(FILE_EVENTS);
		if (e < 0 && ++elapsed < TIMEOUT) break;
		if (e == DONE) write_next(gb);
		else if (e != NEW_CARD && --attempts > 0) start_write(gb);
		else fail(gb, e == FAILED ? SAVE_IO_ERROR : SAVE_NO_CARD);
		break;
	}
	return notice;
}
