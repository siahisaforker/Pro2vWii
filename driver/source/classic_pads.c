#include "classic_pads.h"
#include <string.h>

#define OP_DISCONNECT   0x0406u
#define OP_ACCEPT       0x0409u
#define OP_REJECT       0x040au
#define OP_KEY          0x040bu
#define OP_NO_KEY       0x040cu
#define OP_AUTH         0x0411u
#define OP_ENCRYPT      0x0413u

#define CID_SIGNAL      0x0001u
#define CID_CONTROL     0x0050u
#define CID_INTERRUPT   0x0051u
#define CID_SDP         0x0052u

// the vc driver has no room for sdp
#ifdef PRO2VWII_VC
#define WITH_SDP        0
#else
#define WITH_SDP        1
#endif

#define COMMAND_QUEUE   6
#define SIGNAL_QUEUE    8
// 10 s
#define SETUP_TICKS     1000
#define CLOSE_TICKS     300
#define AUTH_RETRY      20
// biggest report + l2cap header
#define RX_SIZE         88

typedef struct {
    uint8_t address[6];
    uint8_t type;
    bool has_key;
    uint8_t key[16];
} Bond;

typedef struct {
    uint16_t remote;
    // their request, answered when secure
    uint8_t waiting;
    bool open;
    bool config_sent;
    bool ours_done;
    bool theirs_done;
} Channel;

typedef struct {
    ClassicState state;
    const Bond *bond;
    uint16_t handle;
    uint16_t ticks;
    uint8_t auth_wait;
    uint8_t fail_status;
    uint8_t signal_id;
    // control, interrupt, sdp
    Channel channels[2 + WITH_SDP];
    uint8_t rx[RX_SIZE];
    uint16_t rx_have;
    uint16_t rx_total;
    PadDevice device;
} Link;

typedef struct {
    uint16_t opcode;
    uint8_t length;
    uint8_t data[22];
} Command;

typedef struct {
    uint16_t handle;
    uint16_t cid;
    uint8_t length;
    uint8_t data[20];
} Signal;

static ClassicPadsCallbacks s_callbacks;
// address + key from the chip
static uint8_t s_stored[CLASSIC_BONDS_MAX][22];
static unsigned s_stored_count;
static Bond s_bonds[CLASSIC_BONDS_MAX];
static unsigned s_bond_count;
static Link s_links[CLASSIC_PADS_MAX];
static Command s_commands[COMMAND_QUEUE];
static unsigned s_command_count;
static Signal s_signals[SIGNAL_QUEUE];
static unsigned s_signal_count;
// sent, not answered yet
static uint16_t s_sent;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static void wr16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static Bond *find_bond(const uint8_t address[6])
{
    for (unsigned i = 0; i < s_bond_count; ++i) {
        if (!memcmp(s_bonds[i].address, address, 6))
            return &s_bonds[i];
    }
    return NULL;
}

static bool is_le(const Bond *bond)
{
    return bond->type == PAD_XBOX_SERIES || bond->type == PAD_STADIA;
}

static Link *by_address(const uint8_t *address)
{
    for (int i = 0; i < CLASSIC_PADS_MAX; ++i) {
        if (s_links[i].state != CLASSIC_FREE && !memcmp(s_links[i].bond->address, address, 6))
            return &s_links[i];
    }
    return NULL;
}

static Link *by_handle(uint16_t handle)
{
    for (int i = 0; i < CLASSIC_PADS_MAX; ++i) {
        if (s_links[i].state > CLASSIC_ACCEPTING && s_links[i].handle == (handle & 0x0fff))
            return &s_links[i];
    }
    return NULL;
}

static void send_queued(void)
{
    if (s_command_count && !s_sent &&
        s_callbacks.command(s_commands[0].opcode, s_commands[0].data, s_commands[0].length)) {
        s_sent = s_commands[0].opcode;
        memmove(s_commands, s_commands + 1, --s_command_count * sizeof(s_commands[0]));
    }
    if (s_signal_count &&
        s_callbacks.acl(s_signals[0].handle, s_signals[0].cid, s_signals[0].data, s_signals[0].length))
        memmove(s_signals, s_signals + 1, --s_signal_count * sizeof(s_signals[0]));
}

static bool command(uint16_t opcode, const uint8_t *data, uint8_t length)
{
    if (s_command_count >= COMMAND_QUEUE)
        return false;
    Command *c = &s_commands[s_command_count++];
    c->opcode = opcode;
    c->length = length;
    memcpy(c->data, data, length);
    send_queued();
    return true;
}

static void signal(const Link *link, uint8_t code, uint8_t id, const uint8_t *data, uint8_t length)
{
    if (s_signal_count >= SIGNAL_QUEUE || length > sizeof(s_signals[0].data) - 4)
        return;
    Signal *s = &s_signals[s_signal_count++];
    s->handle = link->handle;
    s->cid = CID_SIGNAL;
    s->length = length + 4;
    s->data[0] = code;
    s->data[1] = id;
    wr16(s->data + 2, length);
    if (length)
        memcpy(s->data + 4, data, length);
    send_queued();
}

static void close_link(Link *link, uint8_t status)
{
    if (link->state == CLASSIC_FREE || link->state == CLASSIC_CLOSING)
        return;
    uint8_t data[3];
    wr16(data, link->handle);
    data[2] = 0x13;
    link->fail_status = status;
    link->ticks = 0;
    if (link->state == CLASSIC_READY)
        s_callbacks.lost(link->bond->address);
    if (link->state == CLASSIC_ACCEPTING)
        link->state = CLASSIC_FREE;
    else {
        link->state = CLASSIC_CLOSING;
        command(OP_DISCONNECT, data, 3);
    }
}

static void gone(Link *link, uint8_t status)
{
    const uint16_t handle = link->handle;
    if (link->state == CLASSIC_READY)
        s_callbacks.lost(link->bond->address);
    link->state = CLASSIC_FREE;
    link->fail_status = status;
    for (unsigned i = s_signal_count; i-- > 0;) {
        if (s_signals[i].handle != handle)
            continue;
        --s_signal_count;
        memmove(&s_signals[i], &s_signals[i + 1], (s_signal_count - i) * sizeof(s_signals[0]));
    }
}

static void answer_connect(Link *link, unsigned index, uint16_t result, uint16_t status)
{
    Channel *channel = &link->channels[index];
    uint8_t data[8];
    wr16(data, CID_CONTROL + index);
    wr16(data + 2, channel->remote);
    wr16(data + 4, result);
    wr16(data + 6, status);
    signal(link, 0x03, channel->waiting, data, 8);
}

static void open_channel(Link *link, unsigned index)
{
    Channel *channel = &link->channels[index];
    answer_connect(link, index, 0, 0);
    channel->waiting = 0;
    channel->open = true;
    // mtu 640
    uint8_t data[8] = {0, 0, 0, 0, 0x01, 0x02, 0x80, 0x02};
    wr16(data, channel->remote);
    if (!++link->signal_id)
        ++link->signal_id;
    signal(link, 0x04, link->signal_id, data, 8);
    channel->config_sent = true;
}

// the dualsense asks what services it supports and hangs up if refused
// reply with an empty list, then it opens the hid channels
static void answer_sdp(const Link *link, const uint8_t *p, size_t length)
{
    if (length < 5 || (p[0] != 2 && p[0] != 4 && p[0] != 6) || s_signal_count >= SIGNAL_QUEUE)
        return;
    // reply type, pads transaction id, and 5 bytes (big endian)
    Signal *s = &s_signals[s_signal_count++];
    *s = (Signal){link->handle, link->channels[2].remote, 10, {p[0] + 1, p[1], p[2], 0, 5}};
    if (p[0] != 2) {
        //2 byte list with nothing in it
        s->data[6] = 2;
        s->data[7] = 0x35;
    }
    send_queued();
}

static void secured(Link *link)
{
    if (link->state != CLASSIC_SECURING)
        return;
    link->state = CLASSIC_CHANNELS;
    for (unsigned i = 0; i < 2; ++i) {
        if (link->channels[i].waiting)
            open_channel(link, i);
    }
}

static void check_ready(Link *link)
{
    if (link->state != CLASSIC_CHANNELS)
        return;
    for (unsigned i = 0; i < 2; ++i) {
        const Channel *channel = &link->channels[i];
        if (!channel->open || !channel->ours_done || !channel->theirs_done)
            return;
    }
    const int number = s_callbacks.number(link->bond->address);
    if (number < 0) {
        close_link(link, 0x0d);
        return;
    }
    link->state = CLASSIC_READY;
    pad_device_init(&link->device, link->bond->type, (uint8_t)number);
    // some only talk when pressed
    s_callbacks.report(link->bond->address, &link->device.input);
}

static int channel_index(uint16_t cid)
{
    return cid == CID_CONTROL ? 0 : cid == CID_INTERRUPT ? 1 :
           WITH_SDP && cid == CID_SDP ? 2 : -1;
}

static void one_signal(Link *link, uint8_t code, uint8_t id, const uint8_t *p, uint16_t length)
{
    uint8_t data[12] = {0};
    switch (code) {
    case 0x02: {
        if (length < 4)
            break;
        const uint16_t psm = rd16(p);
        const bool sdp = WITH_SDP && psm == 0x01;
        if (psm != 0x11 && psm != 0x13 && !sdp) {
            // no such service
            wr16(data + 2, rd16(p + 2));
            data[4] = 2;
            signal(link, 0x03, id, data, 8);
            break;
        }
        const unsigned index = sdp ? 2 : psm == 0x13;
        Channel *channel = &link->channels[index];
        memset(channel, 0, sizeof(*channel));
        channel->remote = rd16(p + 2);
        channel->waiting = id;
        if (link->state == CLASSIC_SECURING && !sdp)
            // pending, checking the key
            answer_connect(link, index, 1, 1);
        else
            open_channel(link, index);
        break;
    }
    case 0x04: {
        const int index = length >= 4 ? channel_index(rd16(p)) : -1;
        if (index < 0)
            break;
        wr16(data, link->channels[index].remote);
        data[2] = p[2] & 1;
        signal(link, 0x05, id, data, 6);
        if (!(p[2] & 1))
            link->channels[index].theirs_done = true;
        check_ready(link);
        break;
    }
    case 0x05: {
        const int index = length >= 6 ? channel_index(rd16(p)) : -1;
        if (index < 0)
            break;
        const uint16_t result = rd16(p + 4);
        if (!result && !(p[2] & 1))
            link->channels[index].ours_done = true;
        else if (result && result != 4) {
            // again with their own defaults
            wr16(data, link->channels[index].remote);
            if (!++link->signal_id)
                ++link->signal_id;
            if (link->signal_id < 20)
                signal(link, 0x04, link->signal_id, data, 4);
            else
                close_link(link, 0x0d);
        }
        check_ready(link);
        break;
    }
    case 0x06:
        if (length < 4)
            break;
        signal(link, 0x07, id, p, 4);
        // sdp is done after the lookup
        if ((unsigned)channel_index(rd16(p)) < 2)
            close_link(link, 0x13);
        break;
    case 0x08:
        signal(link, 0x09, id, NULL, 0);
        break;
    case 0x0a: {
        const uint16_t type = length >= 2 ? rd16(p) : 0;
        wr16(data, type);
        if (type == 2)
            // nothing fancy
            signal(link, 0x0b, id, data, 8);
        else if (type == 3) {
            data[4] = 0x02;
            signal(link, 0x0b, id, data, 12);
        } else {
            data[2] = 1;
            signal(link, 0x0b, id, data, 4);
        }
        break;
    }
    default:
        break;
    }
}

static void packet(Link *link, const uint8_t *p, size_t have)
{
    const uint16_t cid = rd16(p + 2);
    size_t length = rd16(p);
    if (length > have - 4)
        length = have - 4;
    p += 4;
    if (cid == CID_SIGNAL) {
        while (length >= 4) {
            const uint16_t size = rd16(p + 2);
            if (size > length - 4)
                break;
            one_signal(link, p[0], p[1], p + 4, size);
            p += 4 + size;
            length -= 4 + size;
        }
    } else if (WITH_SDP && cid == CID_SDP && link->channels[2].open) {
        answer_sdp(link, p, length);
    } else if (cid == CID_INTERRUPT && link->state == CLASSIC_READY && length > 1 && p[0] == 0xa1) {
        if (pad_device_input(&link->device, p + 1, length - 1))
            s_callbacks.report(link->bond->address, &link->device.input);
    }
}

bool classic_pads_acl_input(const uint8_t *in, size_t size)
{
    if (!in || size < 4)
        return false;
    Link *link = by_handle(rd16(in));
    if (!link)
        return false;
    const unsigned part = in[1] >> 4 & 3;
    size_t length = rd16(in + 2);
    if (length > size - 4)
        return true;
    in += 4;
    if (part == 1) {
        // rest of a split one
        if (!link->rx_total)
            return true;
        const size_t room = RX_SIZE - (link->rx_have < RX_SIZE ? link->rx_have : RX_SIZE);
        if (room)
            memcpy(link->rx + link->rx_have, in, length < room ? length : room);
        link->rx_have += length;
        if (link->rx_have >= link->rx_total) {
            const size_t have = link->rx_have < RX_SIZE ? link->rx_have : RX_SIZE;
            link->rx_total = 0;
            packet(link, link->rx, have);
        }
        return true;
    }
    link->rx_total = 0;
    if (length < 4)
        return true;
    if ((size_t)rd16(in) + 4 <= length) {
        packet(link, in, length);
        return true;
    }
    link->rx_total = rd16(in) + 4;
    link->rx_have = length;
    memcpy(link->rx, in, length < RX_SIZE ? length : RX_SIZE);
    return true;
}

static void authenticate(Link *link)
{
    uint8_t data[2];
    wr16(data, link->handle);
    command(OP_AUTH, data, 2);
}

static void connection_request(const Bond *bond, uint8_t link_type)
{
    uint8_t data[7];
    memcpy(data, bond->address, 6);
    Link *link = by_address(bond->address);
    // old link is dead
    if (link)
        gone(link, 0x0b);
    for (int i = 0; !link && i < CLASSIC_PADS_MAX; ++i) {
        if (s_links[i].state == CLASSIC_FREE)
            link = &s_links[i];
    }
    if (!link || link_type != 1) {
        data[6] = 0x0d;
        command(OP_REJECT, data, 7);
        return;
    }
    memset(link, 0, sizeof(*link));
    link->bond = bond;
    link->state = CLASSIC_ACCEPTING;
    // we lead
    data[6] = 0;
    if (!command(OP_ACCEPT, data, 7))
        link->state = CLASSIC_FREE;
}

static bool status_event(uint8_t *event)
{
    const uint16_t opcode = rd16(event + 4);
    if (!s_sent || opcode != s_sent)
        return false;
    s_sent = 0;
    if (event[2] && opcode == OP_ACCEPT) {
        for (int i = 0; i < CLASSIC_PADS_MAX; ++i) {
            if (s_links[i].state == CLASSIC_ACCEPTING)
                gone(&s_links[i], event[2]);
        }
    }
    return true;
}

static const uint8_t *stored_key(const uint8_t *address)
{
    for (unsigned i = 0; i < s_stored_count; ++i) {
        if (!memcmp(s_stored[i], address, 6))
            return s_stored[i] + 6;
    }
    return NULL;
}

static bool address_event(const uint8_t *event)
{
    const uint8_t code = event[0];
    const uint8_t *p = event + 2;
    // status first in these
    const bool shifted = code == 0x12 || code == 0x07;
    if (event[1] < (shifted ? 7 : 6))
        return false;
    const uint8_t *address = p + shifted;
    const Bond *bond = find_bond(address);
    if (!bond || is_le(bond))
        return false;
    if (code == 0x04) {
        if (event[1] < 10)
            return false;
        connection_request(bond, p[9]);
    } else if (code == 0x17) {
        uint8_t data[22];
        memcpy(data, address, 6);
        const uint8_t *key = bond->has_key ? bond->key : stored_key(address);
        if (key)
            memcpy(data + 6, key, 16);
        command(key ? OP_KEY : OP_NO_KEY, data, key ? 22 : 6);
    } else if (code == 0x16)
        // no pairing here
        command(0x040e, address, 6);
    return true;
}

// the wii asked for the chip's keys
static void stored_keys(const uint8_t *event)
{
    const uint8_t *p = event + 3;
    for (unsigned i = 0; i < event[2] && 1 + (i + 1) * 22u <= event[1]; ++i, p += 22) {
        if (!stored_key(p) && s_stored_count < CLASSIC_BONDS_MAX)
            memcpy(s_stored[s_stored_count++], p, 22);
    }
}

static bool credits(uint8_t *event)
{
    const unsigned count = event[2];
    unsigned keep = 0;
    if (count * 4 + 1 > event[1])
        return false;
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *entry = event + 3 + i * 4;
        if (by_handle(rd16(entry)))
            continue;
        if (keep != i)
            memcpy(event + 3 + keep * 4, entry, 4);
        keep++;
    }
    if (keep == count)
        return false;
    event[2] = (uint8_t)keep;
    event[1] = (uint8_t)(1 + keep * 4);
    return !keep;
}

static bool handle_event(const uint8_t *event)
{
    const uint8_t code = event[0];
    // no status in front
    const bool bare = code == 0x1b || code == 0x11 || code == 0x38;
    if (event[1] < (bare ? 2 : 3))
        return false;
    Link *link = by_handle(rd16(event + (bare ? 2 : 3)));
    if (!link)
        return false;
    const uint8_t status = event[2];
    if (code == 0x05) {
        if (!status)
            gone(link, event[1] >= 4 ? event[5] : 0);
    } else if (code == 0x06 && link->state == CLASSIC_SECURING) {
        uint8_t data[3];
        wr16(data, link->handle);
        data[2] = 1;
        if (!status)
            command(OP_ENCRYPT, data, 3);
        else if (status == 0x23 || status == 0x2a)
            // both asked at once
            link->auth_wait = AUTH_RETRY;
        else
            close_link(link, status);
    } else if (code == 0x08 && link->state == CLASSIC_SECURING) {
        if (!status && event[1] >= 4 && event[5])
            secured(link);
        else
            close_link(link, status ? status : 0x25);
    }
    return true;
}

bool classic_pads_hci_event(uint8_t *event, size_t size)
{
    if (!event || size < 3 || !event[1] || (size_t)event[1] + 2 > size)
        return false;
    if (event[0] == 0x15)
        stored_keys(event);
    if (!s_bond_count)
        return false;
    switch (event[0]) {
    case 0x03: {
        if (event[1] < 11)
            return false;
        Link *link = by_address(event + 5);
        if (!link || link->state != CLASSIC_ACCEPTING)
            return false;
        if (event[2]) {
            gone(link, event[2]);
            return true;
        }
        link->handle = rd16(event + 3) & 0x0fff;
        link->ticks = 0;
        if (link->bond->type == PAD_WIIU_PRO)
            // asks for the key itself
            link->state = CLASSIC_CHANNELS;
        else {
            link->state = CLASSIC_SECURING;
            authenticate(link);
        }
        return true;
    }
    case 0x0e:
        if (event[1] < 3 || !s_sent || rd16(event + 3) != s_sent)
            return false;
        s_sent = 0;
        return true;
    case 0x0f:
        return event[1] >= 4 && status_event(event);
    case 0x13:
        return credits(event);
    case 0x04: case 0x07: case 0x12: case 0x16: case 0x17: case 0x18:
    case 0x20: case 0x31: case 0x32: case 0x33: case 0x34: case 0x36: case 0x3d:
        return address_event(event);
    case 0x05: case 0x06: case 0x08: case 0x09: case 0x0b: case 0x0c: case 0x0d:
    case 0x11: case 0x14: case 0x1b: case 0x1c: case 0x1d: case 0x21: case 0x23:
    case 0x2e: case 0x30: case 0x38:
        return handle_event(event);
    default:
        return false;
    }
}

void classic_pads_tick(void)
{
    static uint8_t sent_ticks;
    // answer got lost
    if (!s_sent)
        sent_ticks = 0;
    else if (++sent_ticks >= 100)
        s_sent = 0;
    send_queued();
    for (int i = 0; i < CLASSIC_PADS_MAX; ++i) {
        Link *link = &s_links[i];
        if (link->state == CLASSIC_FREE)
            continue;
        if (link->auth_wait && !--link->auth_wait && link->state == CLASSIC_SECURING)
            authenticate(link);
        if (link->state != CLASSIC_READY) {
            if (++link->ticks >= (link->state == CLASSIC_CLOSING ? CLOSE_TICKS : SETUP_TICKS)) {
                if (link->state == CLASSIC_CLOSING)
                    gone(link, link->fail_status);
                else
                    close_link(link, 0x08);
            }
            continue;
        }
        if (s_signal_count)
            continue;
        if (s_callbacks.rumble)
            link->device.rumble = s_callbacks.rumble(link->device.player);
        uint8_t report[1 + PAD_OUTPUT_MAX];
        const size_t length = pad_device_output(&link->device, report + 1);
        if (!length)
            continue;
        report[0] = 0xa2;
        if (s_callbacks.acl(link->handle, link->channels[1].remote, report, length + 1))
            pad_device_sent(&link->device);
    }
}

void classic_pads_reset(void)
{
    memset(s_links, 0, sizeof(s_links));
    s_command_count = 0;
    s_signal_count = 0;
    s_sent = 0;
}

void classic_pads_init(const ClassicPadsCallbacks *callbacks)
{
    s_callbacks = *callbacks;
    classic_pads_reset();
}

void classic_pads_clear_bonds(void)
{
    s_bond_count = 0;
}

bool classic_pads_add_bond(const uint8_t address[6], uint8_t type, const uint8_t key[16])
{
    if (s_bond_count >= CLASSIC_BONDS_MAX || type >= PAD_TYPES)
        return false;
    Bond *bond = &s_bonds[s_bond_count++];
    memset(bond, 0, sizeof(*bond));
    memcpy(bond->address, address, 6);
    bond->type = type;
    if (key) {
        memcpy(bond->key, key, 16);
        bond->has_key = true;
    }
    return true;
}

bool classic_pads_has_bonds(void)
{
    for (unsigned i = 0; i < s_bond_count; ++i) {
        if (!is_le(&s_bonds[i]))
            return true;
    }
    return false;
}

uint8_t classic_pads_type(const uint8_t address[6])
{
    const Bond *bond = find_bond(address);
    return bond ? bond->type : PAD_XBOX_SERIES;
}

bool classic_pads_linked(const uint8_t address[6])
{
    const Link *link = by_address(address);
    return link && link->state == CLASSIC_READY;
}

bool classic_pads_any_linked(void)
{
    for (int i = 0; i < CLASSIC_PADS_MAX; ++i) {
        if (s_links[i].state != CLASSIC_FREE)
            return true;
    }
    return false;
}

void classic_pads_info(unsigned index, ClassicPadInfo *info)
{
    const Link *link = &s_links[index];
    memset(info, 0, sizeof(*info));
    info->state = link->state;
    info->handle = link->handle;
    info->fail_status = link->fail_status;
    if (link->bond) {
        info->type = link->bond->type;
        memcpy(info->address, link->bond->address, 6);
    }
}
