#include "config.h"

#if OPENWSN_UINJECT_C

#include "opendefs.h"
#include "uinject.h"
#include "sock.h"
#include "async.h"
#include "openserial.h"
#include "packetfunctions.h"
#include "scheduler.h"
#include "IEEE802154E.h"
#include "schedule.h"
#include "icmpv6rpl.h"
#include "idmanager.h"
#include "openrandom.h"
#include "databus.h"
#include "msf.h"
#include "adc/adcread.h"


#include "uart.h"
#include "i2c.h"
#include "bme68x.h"

//=========================== defines =========================================

#define UINJECT_TRAFFIC_RATE 10 ///> the value X indicates 1 packet/X minutes

//=========================== variables =======================================

static sock_udp_t _sock;
static uinject_vars_t uinject_vars;

static const uint8_t uinject_payload[] = "uinject";
static const uint8_t uinject_dst_addr[] = {
        0xbb, 0xbb, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};

//=========================== BME688 ==========================================
// Bosch BME68x driver on top of OpenWSN's i2c_* functions.
//
// Timing: bme68x_init() runs in uinject_init(), which happens BEFORE
// scheduler_start(), so its delays cannot disturb TSCH. At runtime each call
// reads the result of the measurement triggered on the previous call and then
// triggers a new one -- no waiting, so the 140 ms gas heater never blocks a slot.

#define BME688_I2C_ADDR     0x77    // some breakouts strap this to 0x76
#define BME688_HEATER_TEMP  300     // degC
#define BME688_HEATER_DUR   100     // ms

static uint8_t                  bme_addr = BME688_I2C_ADDR;
static struct bme68x_dev        bme_dev;
static struct bme68x_conf       bme_conf;
static struct bme68x_heatr_conf bme_heatr;
static bool                     bme_ok = FALSE;

static int16_t  bme_t;      // temperature,  0.01 degC
static uint32_t bme_p;      // pressure,     Pa
static uint32_t bme_h;      // humidity,     0.001 %RH
static uint32_t bme_g;      // gas,          ohm

static BME68X_INTF_RET_TYPE owsn_i2c_read(uint8_t reg_addr, uint8_t *reg_data,
                                          uint32_t len, void *intf_ptr) {
    i2c_set_addr(*(uint8_t *)intf_ptr);
    i2c_read_bytes(reg_addr, reg_data, len);
    return BME68X_INTF_RET_SUCCESS;
}

static BME68X_INTF_RET_TYPE owsn_i2c_write(uint8_t reg_addr, const uint8_t *reg_data,
                                           uint32_t len, void *intf_ptr) {
    i2c_set_addr(*(uint8_t *)intf_ptr);
    i2c_write_bytes(reg_addr, (uint8_t *)reg_data, len);
    return BME68X_INTF_RET_SUCCESS;
}

static void owsn_delay_us(uint32_t period, void *intf_ptr) {
    volatile uint32_t n = period * 16;      // ~64 MHz core, ~4 cycles per pass
    (void)intf_ptr;
    while (n--) { }
}

// called once from uinject_init(), before the scheduler starts
static void bme688_setup(void) {

    memset(&bme_dev, 0, sizeof(bme_dev));
    bme_dev.intf     = BME68X_I2C_INTF;
    bme_dev.intf_ptr = &bme_addr;
    bme_dev.read     = owsn_i2c_read;
    bme_dev.write    = owsn_i2c_write;
    bme_dev.delay_us = owsn_delay_us;
    bme_dev.amb_temp = 25;

    if (bme68x_init(&bme_dev) != BME68X_OK) {
        bme_ok = FALSE;
        return;
    }

    bme_conf.filter  = BME68X_FILTER_OFF;
    bme_conf.odr     = BME68X_ODR_NONE;
    bme_conf.os_hum  = BME68X_OS_16X;
    bme_conf.os_temp = BME68X_OS_2X;
    bme_conf.os_pres = BME68X_OS_1X;
    bme68x_set_conf(&bme_conf, &bme_dev);

    bme_heatr.enable     = BME68X_ENABLE;
    bme_heatr.heatr_temp = BME688_HEATER_TEMP;
    bme_heatr.heatr_dur  = BME688_HEATER_DUR;
    bme68x_set_heatr_conf(BME68X_FORCED_MODE, &bme_heatr, &bme_dev);

    bme_ok = TRUE;

    // start the first measurement so there is data on the first packet
    bme68x_set_op_mode(BME68X_FORCED_MODE, &bme_dev);
}

// called from the uinject task; must not block
static void bme688_sample(void) {
    struct bme68x_data data;
    uint8_t n_fields = 0;

    if (bme_ok == FALSE) {
        return;
    }

    if (bme68x_get_data(BME68X_FORCED_MODE, &data, &n_fields, &bme_dev) == BME68X_OK
        && n_fields > 0) {
        bme_t = data.temperature;
        bme_p = data.pressure;
        bme_h = data.humidity;
        bme_g = data.gas_resistance;
    }

    // trigger the next measurement; it finishes long before the next call
    bme68x_set_op_mode(BME68X_FORCED_MODE, &bme_dev);
}

//=========================== prototypes ======================================

void uinject_sock_handler(sock_udp_t *sock, sock_async_flags_t type, void *arg);

void _uinject_timer_cb(opentimers_id_t id);

void _uinject_task_cb(void);

//=========================== public ==========================================

void uinject_init(void) {

    // clear local variables
    memset(&_sock, 0, sizeof(sock_udp_t));
    memset(&uinject_vars, 0, sizeof(uinject_vars_t));

    sock_udp_ep_t local;
    local.family = AF_INET6;
    local.port = WKP_UDP_INJECT;

    if (sock_udp_create(&_sock, &local, NULL, 0) < 0) {
        openserial_printf("Could not create socket\n");
        return;
    }

    openserial_printf("Created a UDP socket\n");

    sock_udp_set_cb(&_sock, uinject_sock_handler, NULL);

    // start periodic timer
    uinject_vars.period = UINJECT_PERIOD_MS;
    uinject_vars.timerId = opentimers_create(TIMER_GENERAL_PURPOSE, TASKPRIO_UDP);
    opentimers_scheduleIn(
            uinject_vars.timerId,
            UINJECT_PERIOD_MS,
            TIME_MS,
            TIMER_PERIODIC,
            _uinject_timer_cb
    );
    bme688_setup();
}

//=========================== private =========================================



void uinject_sock_handler(sock_udp_t *sock, sock_async_flags_t type, void *arg) {
    (void) arg;

    char buf[50];

    if (type & SOCK_ASYNC_MSG_RECV) {
        sock_udp_ep_t remote;
        int16_t res;

        if ((res = sock_udp_recv(sock, buf, sizeof(buf), 0, &remote)) >= 0) {
            openserial_printf("Received %d bytes from remote endpoint:\n", res);
            openserial_printf(" - port: %d", remote.port);
            openserial_printf(" - addr: ", remote.port);
            for(int i=0; i < 16; i ++)
                openserial_printf("%x ", remote.addr.ipv6[i]);

            openserial_printf("\n\n");
            openserial_printf("Msg received: %s\n\n", buf);
        }
    }

    if (type & SOCK_ASYNC_MSG_SENT) {
        owerror_t error = *(uint8_t*)arg;
        if (error == E_FAIL) {
            LOG_ERROR(COMPONENT_UINJECT, ERR_MAXRETRIES_REACHED,
                    (errorparameter_t) uinject_vars.counter,
                    (errorparameter_t) 0);
        }
        // allow send next uinject packet
        uinject_vars.busySendingUinject = FALSE;
    }
}


void _uinject_timer_cb(opentimers_id_t id) {
    // calling the task directly as the timer_cb function is executed in
    // task mode by opentimer already
   // if (openrandom_get16b() < (0xffff / UINJECT_TRAFFIC_RATE)) {
        _uinject_task_cb();
    ///}
}

void _uinject_task_cb(void) {
    uint8_t asnArray[5];
    open_addr_t parentNeighbor;
    bool foundNeighbor;

    // don't run if not synch
    if (ieee154e_isSynch() == FALSE) {
        return;
    }

    // don't run on dagroot
    if (idmanager_getIsDAGroot()) {
        opentimers_destroy(uinject_vars.timerId);
        return;
    }

    foundNeighbor = icmpv6rpl_getPreferredParentEui64(&parentNeighbor);
    if (foundNeighbor == FALSE) {
        return;
    }

    if (schedule_hasNegotiatedCellToNeighbor(&parentNeighbor, CELLTYPE_TX) == FALSE) {
        return;
    }

    if (uinject_vars.busySendingUinject == TRUE) {
        // don't continue if I'm still sending a previous uinject packet
        return;
    }

    // if you get here, send a packet
    sock_udp_ep_t remote;
    remote.port = WKP_UDP_INJECT;
    remote.family = AF_INET6;
    memcpy(remote.addr.ipv6, uinject_dst_addr, sizeof(uinject_dst_addr));

    uint8_t payload[50];
    uint8_t len = 0;
    // add 'uinject' string
    memcpy(&payload[len], uinject_payload, sizeof(uinject_payload) - 1);
    len += sizeof(uinject_payload) - 1;
/**/
    bme688_sample();

    payload[len++] = (uint8_t)( bme_t        & 0xff);
    payload[len++] = (uint8_t)((bme_t >>  8) & 0xff);

    payload[len++] = (uint8_t)( bme_p        & 0xff);
    payload[len++] = (uint8_t)((bme_p >>  8) & 0xff);
    payload[len++] = (uint8_t)((bme_p >> 16) & 0xff);
    payload[len++] = (uint8_t)((bme_p >> 24) & 0xff);

    payload[len++] = (uint8_t)( bme_h        & 0xff);
    payload[len++] = (uint8_t)((bme_h >>  8) & 0xff);
    payload[len++] = (uint8_t)((bme_h >> 16) & 0xff);
    payload[len++] = (uint8_t)((bme_h >> 24) & 0xff);

    payload[len++] = (uint8_t)( bme_g        & 0xff);
    payload[len++] = (uint8_t)((bme_g >>  8) & 0xff);
    payload[len++] = (uint8_t)((bme_g >> 16) & 0xff);
    payload[len++] = (uint8_t)((bme_g >> 24) & 0xff);
/**/
 /*   
    uint8_t temp_buff[BUFFER_SIZE];
    uint8_t num_of_bytes = databus_read(SERIAL, temp_buff, 3);
    if(num_of_bytes >= 3)
    {
      //payload[len++] = temp_buff[0];
      payload[len++] = temp_buff[1];
      payload[len++] = temp_buff[2];
    }
    else
    {
      return;
    }
*/    
    payload[len++] = (uint8_t)(idmanager_getMyID(ADDR_16B)->addr_16b[1]);
    payload[len++] = (uint8_t)(idmanager_getMyID(ADDR_16B)->addr_16b[0]);
    // add ticks info
    // add asn
    ieee154e_getAsn(asnArray);
    memcpy(&payload[len], asnArray, sizeof(asnArray));
    len += sizeof(asnArray);
    // add tx cells used
    //payload[len++] = msf_getPreviousNumCellsUsed(CELLTYPE_TX);
    // add rx cells used
    //payload[len++] = msf_getPreviousNumCellsUsed(CELLTYPE_RX);
    // add 16b addr

    uint32_t ticksOn;
    uint32_t ticksInTotal;
    ieee154e_getTicsInfo(&ticksOn, &ticksInTotal);
    memcpy(&payload[len],  &ticksOn, sizeof(ticksOn));
    len += sizeof(ticksOn);
    memcpy(&payload[len],  &ticksInTotal, sizeof(ticksInTotal));
    len += sizeof(ticksInTotal);

    if (sock_udp_send(&_sock, payload, len, &remote) > 0) {
        // set busySending to TRUE
        uinject_vars.busySendingUinject = TRUE;
    }
}

#endif /* OPENWSN_UINJECT_C */
