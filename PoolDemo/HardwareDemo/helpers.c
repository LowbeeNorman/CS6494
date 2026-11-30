#include <stdio.h>
#include <wiringPi.h>
#include <wiringPiI2C.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>

int LCDAddr = 0x27;
int BLEN = 1;
int fd;

#define SDI 5
#define RCLK 4
#define SRCLK 1

const int placePin[] = {12, 3, 2, 0};
unsigned char number[] = {0xc0, 0xf9, 0xa4, 0xb0, 0x99, 0x92, 0x82, 0xf8, 0x80, 0x90};

static atomic_int displayNumber = 0;
static atomic_bool displayRunning = false;
static pthread_t displayThread;

void setDisplayNumber(int value)
{
    if (value < 0) value = 0;
    if (value > 9999) value = 9999;

    atomic_store(&displayNumber, value);
}

void write_word(int data){
        int temp = data;
        if ( BLEN == 1 )
                temp |= 0x08;
        else
                temp &= 0xF7;
        wiringPiI2CWrite(fd, temp);
}

void send_command(int comm){
        int buf;
        // Send bit7-4 firstly
        buf = comm & 0xF0;
        buf |= 0x04;                    // RS = 0, RW = 0, EN = 1
        write_word(buf);
        delay(2);
        buf &= 0xFB;                    // Make EN = 0
        write_word(buf);

        // Send bit3-0 secondly
        buf = (comm & 0x0F) << 4;
        buf |= 0x04;                    // RS = 0, RW = 0, EN = 1
        write_word(buf);
        delay(2);
        buf &= 0xFB;                    // Make EN = 0
        write_word(buf);
}


void send_data(int data){
        int buf;
        // Send bit7-4 firstly
        buf = data & 0xF0;
        buf |= 0x05;                    // RS = 1, RW = 0, EN = 1
        write_word(buf);
        delay(2);
        buf &= 0xFB;                    // Make EN = 0
        write_word(buf);

        // Send bit3-0 secondly
        buf = (data & 0x0F) << 4;
        buf |= 0x05;                    // RS = 1, RW = 0, EN = 1
        write_word(buf);
        delay(2);
        buf &= 0xFB;                    // Make EN = 0
        write_word(buf);
}




void init(){
        send_command(0x33);     // Must initialize to 8-line mode at first
        delay(5);
        send_command(0x32);     // Then initialize to 4-line mode
        delay(5);
        send_command(0x28);     // 2 Lines & 5*7 dots
        delay(5);
        send_command(0x0C);     // Enable display without cursor
        delay(5);
        send_command(0x01);     // Clear Screen
        wiringPiI2CWrite(fd, 0x08);
}

void clear(){
        send_command(0x01);     //clear Screen
        delay(2);
        wiringPiI2CWrite(fd, 0x08);
}

void write(int x, int y, char data[]){
        int addr, i;
        int tmp;
        if (x < 0)  x = 0;
        if (x > 15) x = 15;
        if (y < 0)  y = 0;
        if (y > 1)  y = 1;

        // Move cursor
        addr = 0x80 + 0x40 * y + x;
        send_command(addr);

        tmp = strlen(data);
        for (i = 0; i < tmp; i++){
                send_data(data[i]);
        }
}

void blinkled(int pin){
    pinMode(pin, OUTPUT);// Set LedPin as output to write value to it.
    while(1){
        // LED on
        digitalWrite(pin, LOW);
        printf("...LED on\n");
        delay(500);
        // LED off
        digitalWrite(pin, HIGH);
        printf("LED off...\n");
        delay(500);
    }
}

void toggleled(int pin, bool state){
digitalWrite(pin, state);
}

void hc595_shift(int8_t data)
{
    int i;
    for (i = 0; i < 8; i++)
    {
        digitalWrite(SDI, 0x80 & (data << i));
        digitalWrite(SRCLK, 1);
        delayMicroseconds(1);
        digitalWrite(SRCLK, 0);
    }
    digitalWrite(RCLK, 1);
    delayMicroseconds(1);
    digitalWrite(RCLK, 0);
}

void clearDisplay()
{
    int i;
    for (i = 0; i < 8; i++)
    {
        digitalWrite(SDI, 1);
        digitalWrite(SRCLK, 1);
        delayMicroseconds(1);
        digitalWrite(SRCLK, 0);
    }
    digitalWrite(RCLK, 1);
    delayMicroseconds(1);
    digitalWrite(RCLK, 0);
}

void pickDigit(int digit)
{
    for (int i = 0; i < 4; i++)
    {
        digitalWrite(placePin[i], 0);
    }
    digitalWrite(placePin[digit], 1);
}

void writeDigit(void)
{
    static int currentDigit = 0;
    static unsigned int lastRefresh = 0;

    unsigned int now = micros();

    if ((unsigned int)(now - lastRefresh) < 2000)
        return;

    lastRefresh = now;

    int divisors[] = {1, 10, 100, 1000};

    // Disable all digits
    for (int i = 0; i < 4; i++) {
        digitalWrite(placePin[i], 0);
    }

    // Get digit to display
    int digit = (displayNumber / divisors[currentDigit]) % 10;

    hc595_shift(number[digit]);

    // Enable selected digit
    digitalWrite(placePin[currentDigit], 1);

    currentDigit = (currentDigit + 1) % 4;
}

void *displayLoop(void *arg)
{
    while (atomic_load(&displayRunning)) {
        writeDigit();
        delayMicroseconds(3000);
    }

    return NULL;
}

int startDisplay(void)
{
    atomic_store(&displayRunning, true);

    if (pthread_create(&displayThread, NULL, displayLoop, NULL) != 0) {
        atomic_store(&displayRunning, false);
        return -1;
    }

    return 0;
}

void stopDisplay(void)
{
    atomic_store(&displayRunning, false);
    pthread_join(displayThread, NULL);
}
int digital_initialize(){
    if (wiringPiSetup() == -1)
    {
        printf("setup wiringPi failed !");
        return 1;
    }
    pinMode(SDI, OUTPUT);
    pinMode(RCLK, OUTPUT);
    pinMode(SRCLK, OUTPUT);
    for (int i = 0; i < 4; i++)
    {
        pinMode(placePin[i], OUTPUT);
        digitalWrite(placePin[i], HIGH);
    }

    return 0;



}
