#include "RTOS_tasks.h"

//***************************************************************//
//*---------------VARIABLES, HANDLERS, CLASSES-------------------//
//***************************************************************//

//*-----------------------GYROSCOPE MPU6050---------------------*//
Adafruit_MPU6050 mpu;


//*----------------------------Wi-Fi----------------------------*//
WiFiServer Server(23); // The port number, wich you need to enter in PUTTY (or another software)
WiFiClient Client; // one client should be able to telnet to this ESP32
const char *ssid = ssid_name;
const char *password = password_name;


//*--------FreeRTOS QUEUES, SEMAPHORES, EVENTS (FLAGS)----------*//
// Queues
static QueueHandle_t reading_queue;

// Assign semaphore
SemaphoreHandle_t btnSemaphore;
volatile SemaphoreHandle_t mutex_wait;

// Events (FLAGS)
EventGroupHandle_t scales_flags; // external linkage: also used by func.cpp

//*-------------------------------------------------------------*//
//*----------STACK MONITORING (diagnostic, optional)------------*//
//*-------------------------------------------------------------*//
// STACK_MONITOR is defined in RTOS_tasks.h. When enabled, a low-priority task
// periodically prints each task's minimum free stack ("high-water mark") over
// Serial. Use this to size stacks from real data, then compile it out again.

#ifdef STACK_MONITOR
TaskHandle_t h_task_button   = NULL;
TaskHandle_t h_show_display  = NULL;
TaskHandle_t h_getweight     = NULL;
TaskHandle_t h_get_final     = NULL;
TaskHandle_t h_get_time      = NULL;
TaskHandle_t h_current_wt    = NULL;
TaskHandle_t h_barcode       = NULL;
TaskHandle_t h_gyro          = NULL;
TaskHandle_t h_telnet        = NULL;

// Print words of free stack still remaining at each task's worst point.
// 1 word = 4 bytes on ESP32. A value near 0 means that task nearly overflowed.
static void print_hwm(const char *name, TaskHandle_t h)
{
  if (h != NULL)
    Serial.printf("  %-16s free stack: %5u words (%5u bytes)\n",
                  name, uxTaskGetStackHighWaterMark(h),
                  uxTaskGetStackHighWaterMark(h) * 4);
}

void stack_monitor(void *pvParameters)
{
  while (1)
  {
    Serial.println("---- stack high-water marks (min free ever) ----");
    print_hwm("buttons",        h_task_button);
    print_hwm("show_display",   h_show_display);
    print_hwm("getweight",      h_getweight);
    print_hwm("get_final",      h_get_final);
    print_hwm("get_time",       h_get_time);
    print_hwm("current_weight", h_current_wt);
    print_hwm("barcode",        h_barcode);
    print_hwm("gyro",           h_gyro);
    print_hwm("telnet",         h_telnet);
    Serial.printf("  free heap: %u bytes\n", (unsigned)ESP.getFreeHeap());
    vTaskDelay(10000 / portTICK_PERIOD_MS); // report every 10 s
  }
}
#endif



//*---------------------------DISPLAY---------------------------*//

// DEFINE PINOUTS FOR DISPLAY: scl = 14 // si = 13 // cs = 15 // rs = 12 // rse = 27
U8G2_ST7565_ERC12864_1_4W_SW_SPI u8g2 ( U8G2_R0, /* scl=*/  14 , /* si=*/  13 , /* cs=*/  15 , /* rs=*/  12 , /* rse=*/  27 ) ;


//*-------------------------HX711 ADC---------------------------*//

// DEFINE PINs FOR TWO HX711
const int LOADCELL1_DOUT_PIN = 32;
const int LOADCELL1_SCK_PIN = 33;
const int LOADCELL2_DOUT_PIN = 25;
const int LOADCELL2_SCK_PIN = 26;

// CLASSES
HX711 scale1; // HX711
HX711 scale2; //  HX711 (2)
RTC_PCF8563 rtc; // REAL TIME CLOCK PCF8563

// DEFINE VARIABLES FOR HX711
double reading1;
double reading2;
double reading1print;
double reading2print;
double final_weight;
double current_weight_disp;
double coefficient;
double mas[CALC_ARRAY_SIZE];
double average = 0;

// --- Guarded shared state -------------------------------------------------
// reading1/reading2 are written by getweight() and read by several tasks.
// These accessors serialize access so a reader can't catch a half-updated
// pair. date_time_mutex does the same for the date_time[] string.
SemaphoreHandle_t readings_mutex; // created in setup()
SemaphoreHandle_t date_time_mutex; // created in setup()

void set_readings(double r1, double r2)
{
  if (xSemaphoreTake(readings_mutex, portMAX_DELAY) == pdTRUE)
  {
    reading1 = r1;
    reading2 = r2;
    xSemaphoreGive(readings_mutex);
  }
}

void get_readings(double *r1, double *r2)
{
  if (xSemaphoreTake(readings_mutex, portMAX_DELAY) == pdTRUE)
  {
    *r1 = reading1;
    *r2 = reading2;
    xSemaphoreGive(readings_mutex);
  }
}


//*-------------------REAL TIME CLOCK---------------------------*//
// DEFINE VARIABLES FOR REAL TIME CLOCK
char date_time [50] = "";


//*-------------------BARCODE SCANNER---------------------------*//
// DEFINE VARIABLES FOR BARCODE SCANNER
char barcode_data[BARCODE_DATA_SIZE] = "";

//*---------------UART INPUT GYROSCOPE DATA---------------------*//
// GYRO DATA
char gyro_data[GYRO_DATA_SIZE] = "";

//*-----------------------BUTTONS-------------------------------*//
// DEFINE BUTTON FLAGS
int left_up_button; // FREE BUTTON
int left_down_button; // CALIBRATE BUTTON
int right_up_button; // SAVE BUTTON
int right_down_button; // WEIGHTING BUTTON


//***************************************************************//
//*--------------------FreeRTOS FUNCTIONS------------------------//
//***************************************************************//

//*-------------------------------------------------------------*//
//*----------------------INTERRUPT HANDLER----------------------*//
//*-------------------------------------------------------------*//

void IRAM_ATTR ISR_btn() // IRAM_ATTR means, that we use RAM (wich more faster and recommended for interrupts).
//ISR - interrupt service routine. Macro to release a semaphore from interruption. The semaphore must have previously 
//been created with a call to xSemaphoreCreateBinary() or xSemaphoreCreateCounting().
{
  xSemaphoreGiveFromISR( btnSemaphore, NULL ); 
}

//*-------------------------------------------------------------*//
//*-------------------BUTTONS FREERTOS TASK---------------------*//
//*-------------------------------------------------------------*//

void task_button(void *pvParameters) // create button RTOS task
{
  bool isISR = true;
  bool state_btn1 = true, state_btn2 = true, state_btn3 = true, state_btn4 = true; // assign four buttons
  
  pinMode(BUTTON_DOWN, INPUT);
  pinMode(BUTTON_UP, INPUT);
  pinMode(BUTTON_RIGHT, INPUT_PULLUP);
  pinMode(BUTTON_LEFT, INPUT_PULLUP);

  btnSemaphore = xSemaphoreCreateBinary(); // create simple binary semaphore

  xSemaphoreTake(btnSemaphore, 100); // taking semaphore to avoid false trigger of the button

  attachInterrupt(BUTTON_DOWN, ISR_btn, FALLING); // launch four interrupt handlers (button short-circuit to GND)
  attachInterrupt(BUTTON_UP, ISR_btn, FALLING);
  attachInterrupt(BUTTON_RIGHT, ISR_btn, FALLING);
  attachInterrupt(BUTTON_LEFT, ISR_btn, FALLING);

  while (true)
  {
    if (isISR) // interrupt handlers 
    {
      xSemaphoreTake(btnSemaphore, portMAX_DELAY);
      detachInterrupt(BUTTON_DOWN); //Turns off the given interrupt.
      detachInterrupt(BUTTON_UP);
      detachInterrupt(BUTTON_RIGHT);
      detachInterrupt(BUTTON_LEFT);
      isISR = false;
    }
    else
    {
      bool st1 = digitalRead(BUTTON_DOWN);
      bool st2 = digitalRead(BUTTON_UP);
      bool st3 = digitalRead(BUTTON_RIGHT);
      bool st4 = digitalRead(BUTTON_LEFT);

      if  (st1 != state_btn1)
      {
        state_btn1 = st1;
        if (st1 == LOW) 
          right_down_button = 1;
        else 
          right_down_button = 0;
      }

      if  (st2 != state_btn2)
      {
        state_btn2 = st2;
        if (st2 == LOW) 
          right_up_button = 1;
        else
          right_up_button = 0;
      }

      if  (st3 != state_btn3)
      {
        state_btn3 = st3;
        if (st3 == LOW) 
          left_up_button = 1;
        else 
          left_up_button = 0;
      }

      if  (st4 != state_btn4)
      {
        state_btn4 = st4;
        if (st4 == LOW) 
          left_down_button = 1;
        else 
          left_down_button = 0;
      }
      if (st1 == HIGH && st2 == HIGH && st3 == HIGH && st4 == HIGH)
      {
        attachInterrupt(BUTTON_DOWN, ISR_btn, FALLING);
        attachInterrupt(BUTTON_UP, ISR_btn, FALLING);
        attachInterrupt(BUTTON_RIGHT, ISR_btn, FALLING);
        attachInterrupt(BUTTON_LEFT, ISR_btn, FALLING);
        isISR = true;
      }
      vTaskDelay(100 / portTICK_PERIOD_MS); // WAIT mode for 100 system ticks.
    }
  }
}


//*-------------------------------------------------------------*//
//*-------------------DISPLAY FREERTOS TASK---------------------*//
//*-------------------------------------------------------------*//

void show_display(void *pvParameters) // create display menu task
{
  // scales_flags is now created in setup() before any task runs.
  xEventGroupClearBits(scales_flags, WEIGHTING | SD_CARD_ERROR | READING1_OOR_ERROR | BARDODE_DATA_FLAG | FINAL_WEIGHT | \
  WIFI_FLAG | SERVICE_MODE | WIFI_DATA | RTC_ERROR | EMPTY_SCALE );
  Serial.begin(115200);
  u8g2. begin ( ) ;
  u8g2. setContrast  (10) ;
  u8g2. enableUTF8Print ( ) ;
  // Guard SD init + header write: getweight() shares the SPI bus and may
  // already be running, so serialize this startup access under mutex_wait.
  if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE)
  {
    if(!SD.begin())
    {
      Serial.println("Card Mount Failed");
      xEventGroupSetBits(scales_flags, SD_CARD_ERROR );
    }
    else
    {
      write_log_header(SD, "/log.csv");
    }
    xSemaphoreGive(mutex_wait);
  }
  int i = 0;
  while (true)
  {
    if (i < 1)
    {
      start_page();
      vTaskDelay(5000 / portTICK_PERIOD_MS);
      i++;
    }
    if (i < 2)
    {
      if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
      {
#ifndef WITHOUT_TARE
        while (left_down_button != 1) // While "CALIBRATE" buttun is not pressed, the cycle will be indefinite
        {
          second_page();
          vTaskDelay(50 / portTICK_PERIOD_MS);
        }
        
        
#endif
      }      
      coefficient = reading1/reading2; 
      Serial.print("Reading 1 value - ");
      Serial.println(reading1);
      Serial.print("Reading 2 value - ");
      Serial.println(reading2);
      Serial.print("Coefficient value - ");
      Serial.println(coefficient, 4);
      if (coefficient < 0.75 || coefficient > 0.85) // outside expected band -> needs recalibration
        xEventGroupSetBits(scales_flags, CALIBRATION_FLAG );
      reading1print = reading1;
      reading2print = reading2;
      i++;
    }
    u8g2. firstPage ( ) ;
    do  
    {
      if ((xEventGroupGetBits(scales_flags) & CALIBRATION_FLAG) == CALIBRATION_FLAG)
      {

      }
      if ((xEventGroupGetBits(scales_flags) & RTC_ERROR) != RTC_ERROR)
      {
        u8g2.setFont(u8g2_font_siji_t_6x10); // Width 12, Height 12
        u8g2.drawGlyph(66, 10, 0xE016);
      }
      if ((xEventGroupGetBits(scales_flags) & WIFI_DATA) == WIFI_DATA)
      {
        u8g2.setFont(u8g2_font_siji_t_6x10); // Width 12, Height 12
        u8g2.drawGlyph(44, 10, 0xE12F);
      }
      if ((xEventGroupGetBits(scales_flags) & WIFI_FLAG) == WIFI_FLAG)
      {
        u8g2.setFont(u8g2_font_siji_t_6x10); // Width 12, Height 12
        u8g2.drawGlyph(33, 10, 0xE219);
      }
      if ((xEventGroupGetBits(scales_flags) & SD_CARD_ERROR) != SD_CARD_ERROR)
      {
        u8g2.setFont(u8g2_font_siji_t_6x10); // Width 12, Height 12
        u8g2.drawGlyph(55, 10, 0xE1D6);
      }
      if ((xEventGroupGetBits(scales_flags) & SD_CARD_ERROR) == SD_CARD_ERROR)
      {
        u8g2.setFont(u8g2_font_siji_t_6x10);
        u8g2.drawGlyph(55, 10, 0xE1C4);
      }
      if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(5, 20);
        u8g2.print("coeff = ");

        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(40, 20);
        u8g2.print(coefficient, 4);
      }
      if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) == SERVICE_MODE)
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(5, 20);
        u8g2.print("SERVICE MODE");    
      }
      if ((xEventGroupGetBits(scales_flags) & BARDODE_DATA_FLAG) != BARDODE_DATA_FLAG)
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(5, 30);
        u8g2.print(reading1print);
        
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(80, 30);
        u8g2.print(reading2print); 
      }
      if ((xEventGroupGetBits(scales_flags) & BARDODE_DATA_FLAG) == BARDODE_DATA_FLAG)
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(5, 30);
        u8g2.print(barcode_data);
      }

      u8g2.setFont(u8g2_font_fivepx_tr);
      u8g2.setCursor(90, 20);
      u8g2.print(current_weight_disp, 2);

      if (reading2 < 1000.00)
      {
        xEventGroupSetBits(scales_flags, EMPTY_SCALE );
      }

      u8g2.setFont(u8g2_font_7x13B_tf);
      u8g2.setCursor(30, 45);

      if (((xEventGroupGetBits(scales_flags) & EMPTY_SCALE) == EMPTY_SCALE) && ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE))
      {
        u8g2.print("PUT&PRESS");
      }

      if (((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE) && ((xEventGroupGetBits(scales_flags) & EMPTY_SCALE) != EMPTY_SCALE))
      {
        if (final_weight == false)
        {
          u8g2.print("WAIT...");
        }
        else
        {
          u8g2.print(final_weight, 2);
        }
      }
      if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) == SERVICE_MODE)
      {
        u8g2.setFont(u8g2_font_7x13B_tf);
        u8g2.setCursor(15, 45);
        u8g2.print("SERVICE MODE");
      }

      u8g2.setFont(u8g2_font_fivepx_tr);
      u8g2.setCursor(5, 55);
      u8g2.print(date_time);

      if (left_up_button == 1)
      {
        if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE) 
        {
          u8g2.drawButtonUTF8(0, 5, U8G2_BTN_INV|U8G2_BTN_BW2, 0,  0,  0, "SERVICE" );
          u8g2.drawButtonUTF8(5, 11, U8G2_BTN_INV|U8G2_BTN_BW2, 0,  0,  0, "MODE" );
          while(1)
          {
            if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
            {
              xEventGroupSetBits(scales_flags, SERVICE_MODE );
              Serial.println("service_mode = true");
              vTaskDelay(200 / portTICK_PERIOD_MS);
              break;
            }
            if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) == SERVICE_MODE)
            {
              xEventGroupClearBits(scales_flags, SERVICE_MODE );
              Serial.println("service_mode = false");
              vTaskDelay(200 / portTICK_PERIOD_MS);
              break;
            }
          }
          
        }
        xSemaphoreGive(mutex_wait);
      }
      else
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(0, 5);
        u8g2.print("SERVICE");
        u8g2.setCursor(5, 11);
        u8g2.print("MODE");
      }


      if (left_down_button == 1)
      {
        if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE) 
        {
          u8g2.drawButtonUTF8(0, 64, U8G2_BTN_INV|U8G2_BTN_BW2, 0,  2,  2, "CALIBRATE" );
          coefficient = reading1/reading2;
          reading1print = reading1;
          reading2print = reading2;
#ifdef SERIAL_FOR_DEBUG
          Serial.print("Reading 1 value - ");
          Serial.println(reading1);
          Serial.print("Reading 2 value - ");
          Serial.println(reading2);
          Serial.print("Coefficient value - ");
          Serial.println(coefficient, 4);
#endif
          xEventGroupClearBits(scales_flags, BARDODE_DATA_FLAG);
          vTaskDelay(20 / portTICK_PERIOD_MS);
        }
        xSemaphoreGive(mutex_wait);
      }
      else
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(0, 64);
        u8g2.print("CALIBRATE");
      }

      if (right_up_button == 1)
      {
        if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE) 
        {
          u8g2.drawButtonUTF8(105, 10, U8G2_BTN_INV|U8G2_BTN_BW2, 0,  0,  0, "SAVE" );
          xEventGroupClearBits(scales_flags, BARDODE_DATA_FLAG);
          if ((xEventGroupGetBits(scales_flags) & SD_CARD_ERROR) != SD_CARD_ERROR)
          {
            append_data_to_log();
            vTaskDelay(30 / portTICK_PERIOD_MS);
            memset(barcode_data, '\0', sizeof(barcode_data));
          }
          else
          {
            u8g2. firstPage ( ) ;
            do
            {
              u8g2.setFont(u8g2_font_t0_16b_tf);
              u8g2.setCursor(15, 15);
              u8g2.print("SD card ERROR");
              vTaskDelay(100 / portTICK_PERIOD_MS);
            }
            while ( u8g2.nextPage() );
          }
            
        
          
        }
        xSemaphoreGive(mutex_wait);
      }
      else
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(105, 10);
        u8g2.print("SAVE");
      }
      
      
      if (right_down_button == 1)
      {
        if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE) 
        {
          u8g2.drawButtonUTF8(85, 64, U8G2_BTN_INV|U8G2_BTN_BW2, 0,  2,  2, "WEIGHTING" );
          xEventGroupSetBits(scales_flags, FINAL_WEIGHT ); //Set the FINAL_WEIGHT flag to "1"
          xEventGroupClearBits(scales_flags, EMPTY_SCALE );
        }
        xSemaphoreGive(mutex_wait);
      }
      else
      {
        u8g2.setFont(u8g2_font_fivepx_tr);
        u8g2.setCursor(85, 64);
        u8g2.print("WEIGHTING");
      }
      
    }
    while ( u8g2.nextPage() );
    vTaskDelay(100 / portTICK_PERIOD_MS); // Without this delay, Watchdog Timer always gets triggered
  }

}

//*-------------------------------------------------------------*//
//*------------------WEIGHTING PROCESS TASKs--------------------*//
//*-------------------------------------------------------------*//

void getweight(void *pvParameters)
{
  scale1.begin(LOADCELL1_DOUT_PIN, LOADCELL1_SCK_PIN);
  scale1.set_scale(1);
#ifndef WITHOUT_TARE
  scale1.tare();
#endif
#ifdef WITHOUT_TARE
  scale1.set_offset(51100);
#endif
  scale2.begin(LOADCELL2_DOUT_PIN, LOADCELL2_SCK_PIN);
  scale2.set_scale(1);
#ifndef WITHOUT_TARE
  scale2.tare();
#endif
#ifdef WITHOUT_TARE
  scale2.set_offset(211800);
#endif
  while (1)
  {
    if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE)
    {
      double current_weight;
      double r1 = scale1.get_units(3);
      double r2 = scale2.get_units(3);
      set_readings(r1, r2);
      current_weight = (r1 != 0.0) ? (r2*COMPENSATION_WEIGHT*coefficient)/r1 : 0.0; // guard div-by-zero
#ifdef SERIAL_FOR_DEBUG      
      Serial.print("Calculated value                 ");
      Serial.println(current_weight);
#endif
      if (xQueueSend(reading_queue, &current_weight, portMAX_DELAY) == pdPASS) 
      {
#ifdef SERIAL_FOR_DEBUG
        Serial.print("Value was sent to queue         ");
        Serial.println(current_weight);
#endif
        xEventGroupClearBits(scales_flags, QUEUE_ERROR); // success
      }
      else
      {
        xEventGroupSetBits(scales_flags, QUEUE_ERROR); // send failed
      }
    }
    xSemaphoreGive(mutex_wait);
    vTaskDelay(20 / portTICK_PERIOD_MS); //The unit of portTICK_PERIOD_MS is milliseconds
    
  }
}

    

void get_final_weight(void *pvParameters)
{
  while (1)
  { 
    if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE) // If SERVICE_MODE is OFF
    {
      if ((xEventGroupGetBits(scales_flags) & FINAL_WEIGHT) == FINAL_WEIGHT) // If FINAL_WEIGHT flag is ON clear the array and fill with 0
      {
        for (int i = 0; i < CALC_ARRAY_SIZE; i++) {mas[i] = 0;}
        average = 0;
        final_weight = 0;
        xEventGroupClearBits(scales_flags, FINAL_WEIGHT); // FINAL_WEIGHT flag is OFF now
      }
      while ((xEventGroupGetBits(scales_flags) & FINAL_WEIGHT) != FINAL_WEIGHT) // While the FINAL_WEIGHT flag is 0 calculate the median value
      {
        median_calc();
      }
    }
    else
      vTaskDelay(5000 / portTICK_PERIOD_MS);
  }
}

void median_calc()
{
  int count = 0; // how many samples we actually collected (loop may break early)
  for (int i = 0; i < CALC_ARRAY_SIZE; i++)
  {
    double temp_weight;
    if (xQueueReceive(reading_queue, &temp_weight, portMAX_DELAY) == pdPASS) 
    {
#ifdef SERIAL_FOR_DEBUG
      Serial.print(i);
      Serial.print("     Value received to queue:         ");
      Serial.println(temp_weight);
#endif
      xEventGroupClearBits(scales_flags, QUEUE_ERROR); // success
    }
    else
    {
      xEventGroupSetBits(scales_flags, QUEUE_ERROR); // receive failed
    }
    mas[i] = temp_weight;
    count++;
    if ((xEventGroupGetBits(scales_flags) & FINAL_WEIGHT) == FINAL_WEIGHT) //If FINAL_WEIGHT flag is ON stop the cycle
      break;
    vTaskDelay(20 / portTICK_PERIOD_MS);
  }

  if (count <= 0)
  {
    // Nothing collected (should not happen, but stay defined).
    return;
  }

  // Sort only the samples we actually collected, not the whole array — the
  // tail of mas[] may hold zeros/stale values if the loop broke early.
  qsort(mas, count, sizeof(double), cmpfunc);

  // Trimmed mean: discard TRIM_PERCENT of samples from each end (killing the
  // motion-spike outliers a median would reject), then average the middle,
  // which recovers precision a lone median throws away.
  int trim = (count * TRIM_PERCENT) / 100;
  if (2 * trim >= count) trim = 0; // too few samples to trim — use them all

  if (count < 3)
  {
    // 1-2 samples: nothing meaningful to trim; take the middle (median-style).
    final_weight = mas[count / 2];
  }
  else
  {
    double sum = 0;
    int n = 0;
    for (int i = trim; i < count - trim; i++)
    {
      sum += mas[i];
      n++;
    }
    final_weight = (n > 0) ? (sum / n) : mas[count / 2];
  }

  Serial.println(final_weight);
}

void show_current_weight(void *pvParameters)
{
  while (1)
  {
    if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
    {
      current_weight_disp = (reading2*COMPENSATION_WEIGHT*coefficient)/reading1;
      vTaskDelay(500 / portTICK_PERIOD_MS);
#ifdef SERIAL_FOR_DEBUG
      Serial.print("reading1 = ");
      Serial.println(reading1);
      Serial.print("reading2 = ");
      Serial.println(reading2);
#endif
    }
    else
      vTaskDelay(5000 / portTICK_PERIOD_MS);
  }
}

//*-------------------------------------------------------------*//
//*--------------------REAL TIME CLOCK TASK---------------------*//
//*-------------------------------------------------------------*//

void get_time(void *pvParameters)
{
  rtc.begin();
  if (! rtc.begin()) 
  {
    xEventGroupSetBits(scales_flags, RTC_ERROR );
  }
  rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  rtc.start();
  while (1)
  {
    DateTime now = rtc.now();
    if (xSemaphoreTake(date_time_mutex, portMAX_DELAY) == pdTRUE)
    {
      if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
      {
        if ((now.year() < 2030) && (now.hour() < 24))
          sprintf(date_time, "%02d/%02d/%04d        %02d:%02d:%02d", now.day(), now.month(), now.year(), now.hour(), \
          now.minute(), now.second());
      }
      else
      {
        if ((now.year() < 2030) && (now.hour() < 24))
          sprintf(date_time, "%02d/%02d/%04d-%02d:%02d:%02d", now.day(), now.month(), now.year(), now.hour(), \
          now.minute(), now.second());
      }
      xSemaphoreGive(date_time_mutex);
    }
    vTaskDelay(300 / portTICK_PERIOD_MS);
  }
}


//*-------------------------------------------------------------*//
//*-----------------------BARCODE TASK--------------------------*//
//*-------------------------------------------------------------*//

// Serial2 is shared by the barcode scanner (57600) and the gyroscope (115200)
// at different baud rates. Only one task uses it at a time (gated by
// SERVICE_MODE), but this helper makes that ownership explicit and safe:
// it re-begins the UART only when the requested baud actually changes, under
// mutex_wait so a switch can't happen mid-transfer.
static uint32_t serial2_current_baud = 0;
static void serial2_claim(uint32_t baud)
{
  if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE)
  {
    if (serial2_current_baud != baud)
    {
      Serial2.begin(baud, SERIAL_8N1, RXD2, TXD2);
      serial2_current_baud = baud;
    }
    xSemaphoreGive(mutex_wait);
  }
}

void barcode_scanner(void *pvParameters)
{
  serial2_claim(57600);
  int data_symbol;
  while (1)
  {
    if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) != SERVICE_MODE)
    {
      serial2_claim(57600); // ensure UART is at barcode baud while in normal mode
      if (Serial2.available()) 
      {
        data_symbol = 0;
        while (Serial2.available() && (data_symbol < BARCODE_DATA_SIZE))
          {
            barcode_data[data_symbol] = (char(Serial2.read()));
            data_symbol++;
          }
        Serial.println(barcode_data);
        if (data_symbol > 5)
        {
          xEventGroupSetBits(scales_flags, BARDODE_DATA_FLAG );
        }
      }
      else
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
    else
      vTaskDelay(5000 / portTICK_PERIOD_MS);
    
  }
}

//*-------------------------------------------------------------*//
//*--------------GET DATA FROM GYROSCOPE TASK-------------------*//
//*-------------------------------------------------------------*//

void gyroscope_data(void *pvParameters)
{
  serial2_claim(115200);
  int data_symbol;
  while (1)
  {
    if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) == SERVICE_MODE)
    {
      serial2_claim(115200); // ensure UART is at gyro baud while in service mode
      if (gyro_data[0] == 0)
      {
        if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE)
        {
          data_symbol = 0;
          while (Serial2.available() && (data_symbol < GYRO_DATA_SIZE))
          {

            gyro_data[data_symbol] = (char(Serial2.read()));
            if (gyro_data[data_symbol] == 'Q')
            {
              gyro_data[data_symbol] = '\r';
              break;
            }
            data_symbol++;
          }
          Serial.println(gyro_data);
        }
        xSemaphoreGive(mutex_wait);
        vTaskDelay(300 / portTICK_PERIOD_MS);
        Serial2.println('B');
      }
      else
      {
        Serial.println("Waiting for the packet");
        vTaskDelay(300 / portTICK_PERIOD_MS);
      }
    }
    else
      vTaskDelay(5000 / portTICK_PERIOD_MS);
      
  }
}

//*-------------------------------------------------------------*//
//*----------------ESP32 Wi-Fi TELNET Server--------------------*//
//*-------------------------------------------------------------*//

void telnet_server(void *pvParameters)
{
  int8_t i;
  Serial.print("\nAttaching to WiFi '" + String(ssid) + String("' ..."));

  WiFi.begin(ssid, password);
  
  Serial.print(" attached to WiFi.\nConnecting to network ... ");
  for (i = 60; i != 0; i--) 
  {
    if (WiFi.status() == WL_CONNECTED)
    {
      xEventGroupSetBits(scales_flags, WIFI_FLAG );
      break;
    }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
  if (i == 0) 
  {
    Serial.println("Network connection failed!\nRestarting ESP32!");
    vTaskDelay(50 / portTICK_PERIOD_MS);
    //ESP.restart();
  }
  
  Serial.print(" network connected.\nLocal IP address: ");
  Serial.println(WiFi.localIP());
  Server.begin();
  Server.setNoDelay(true);
  Serial.print("Ready! Use port 23 to connect.");
  while (1)
  {
    if ((xEventGroupGetBits(scales_flags) & SERVICE_MODE) == SERVICE_MODE)
    {
      if (xSemaphoreTake(mutex_wait, portMAX_DELAY) == pdTRUE)
      {
        
        if (WiFi.status() != WL_CONNECTED) // Check if WiFi is connected
        {
          xEventGroupClearBits(scales_flags, WIFI_FLAG);
          Serial.println("WiFi not connected! Retrying ...");
          if (Client) Client.stop();
        }
        if (Server.hasClient()) //check if there are any new clients
        {
          Client = Server.available();
          if (!Client) Serial.println("available broken");  // If Client = false, print message
          Serial.print("New client: ");
          Serial.println(Client.remoteIP());
        }
        if (Client.connected())
        {
          xEventGroupSetBits(scales_flags, WIFI_DATA );
          char scales_data[350];
          snprintf(scales_data, sizeof(scales_data), "%s %s %s %.2lf %s %.2lf %s", \
          "Date/Time:", date_time, \
          "Reading1:", reading1, \
          "Reading2:", reading2, " ");
          strcat(scales_data, gyro_data);
          Client.println(scales_data);
          Serial.println(scales_data);
          memset(gyro_data, 0, sizeof(gyro_data));
        }
        
      }
      xSemaphoreGive(mutex_wait);
      vTaskDelay(500 / portTICK_PERIOD_MS);
      xEventGroupClearBits(scales_flags, WIFI_DATA );
    }
    else
      vTaskDelay(5000 / portTICK_PERIOD_MS);
  }

}


//*-------------------------------------------------------------*//
//*----------------------FREERTOS SETUP-------------------------*//
//*-------------------------------------------------------------*//


void setup ( void )  
{ 
  mutex_wait = xSemaphoreCreateMutex();
  readings_mutex = xSemaphoreCreateMutex();
  date_time_mutex = xSemaphoreCreateMutex();
  scales_flags = xEventGroupCreate(); // created before any task reads it
  reading_queue = xQueueCreate(1, sizeof(double));

#ifdef STACK_MONITOR
  xTaskCreate(task_button, "buttons", 4096, NULL, 3, &h_task_button);
  xTaskCreate(show_display, "show_display", 8192, NULL, 2, &h_show_display);
  xTaskCreate(getweight, "getweight", 2048, NULL, 7, &h_getweight);
  xTaskCreate(get_final_weight, "get_final_weight", 2048, NULL, 7, &h_get_final);
  xTaskCreate(get_time, "get_time", 2048, NULL, 2, &h_get_time);
  xTaskCreate(show_current_weight, "current_weight", 2048, NULL, 3, &h_current_wt);
  xTaskCreate(barcode_scanner, "barcode_scanner", 2048, NULL, 2, &h_barcode);
  xTaskCreate(gyroscope_data, "gyroscope data", 4096, NULL, 2, &h_gyro);
  xTaskCreatePinnedToCore(telnet_server, "telnet server", 8192, NULL, 3, &h_telnet, 1);
  // Monitor runs at the lowest priority so it never steals time from real work.
  xTaskCreate(stack_monitor, "stack_monitor", 2048, NULL, 1, NULL);
#else
  xTaskCreate(task_button, "buttons", 4096, NULL, 3, NULL);
  xTaskCreate(show_display, "show_display", 8192, NULL, 2, NULL);
  xTaskCreate(getweight, "getweight", 2048, NULL, 7, NULL);
  xTaskCreate(get_final_weight, "get_final_weight", 2048, NULL, 7, NULL);
  xTaskCreate(get_time, "get_time", 2048, NULL, 2, NULL);
  xTaskCreate(show_current_weight, "current_weight", 2048, NULL, 3, NULL);
  xTaskCreate(barcode_scanner, "barcode_scanner", 2048, NULL, 2, NULL);
  xTaskCreate(gyroscope_data, "gyroscope data", 4096, NULL, 2, NULL);
  xTaskCreatePinnedToCore(telnet_server, "telnet server", 8192, NULL, 3, NULL, 1);
#endif
}
 
void loop ( void )  
{
  vTaskDelay(50 / portTICK_PERIOD_MS);
}


