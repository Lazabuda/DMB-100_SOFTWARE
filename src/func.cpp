#include "RTOS_tasks.h"

extern char date_time[50];
extern double reading1;
extern double reading2;
extern double reading1print;
extern double reading2print;
extern double final_weight;
extern double current_weight_disp;
extern double coefficient;
extern char barcode_data[BARCODE_DATA_SIZE];
// scales_flags, date_time_mutex, readings_mutex and the get/set_readings
// accessors are declared in RTOS_tasks.h (included above).

extern U8G2_ST7565_ERC12864_1_4W_SW_SPI u8g2;
//SD class
File myFile;

//***************************************************************//
//*---------------------SD CARD FUNCTIONS------------------------//
//***************************************************************//

//*-------------------------------------------------------------*//
//*---------------------READ FROM SD CARD-----------------------*//
//*-------------------------------------------------------------*//

void readFile(fs::FS &fs, const char * path)
{
  Serial.printf("Reading file: %s\n", path);
  Serial.println();
  myFile = fs.open(path);
  if(!myFile)
  {
    Serial.println("Failed to open file for reading");
    return;
  }

  Serial.print("Read from file: ");
  Serial.println();
  while(myFile.available())
  {
    Serial.write(myFile.read());
  }
  myFile.close();
}

//*-------------------------------------------------------------*//
//*-----------------WRITE HEADER TO LOG FILE--------------------*//
//*-------------------------------------------------------------*//


void write_log_header(fs::FS &fs, const char * path)
{
  myFile = fs.open(path, FILE_APPEND);
  if(!myFile)
  {
    Serial.println("Failed to open file for writing");
    return;
  }
  myFile.print("date/time");
  myFile.print(",");
  myFile.print("Weight");
  myFile.print(",");
  myFile.print("Barcode_data");
  myFile.print(",");
  myFile.print("current_weight");
  myFile.print(",");
  myFile.print("coefficient");
  myFile.print(",");
  myFile.print("reading1");
  myFile.print(",");
  myFile.print("reading2");
  myFile.println();
  myFile.close();
}

//*-------------------------------------------------------------*//
//*-----------------APPEND DATA TO LOG FILE---------------------*//
//*-------------------------------------------------------------*//

bool appendFile(fs::FS &fs, const char * path)
{
  Serial.printf("Appending to file: %s\n", path);
  Serial.println();
  myFile = fs.open(path, FILE_APPEND);
  if(!myFile)
  {
    Serial.println("Failed to open file for appending");
    return false;
  }
  // Snapshot date_time under its mutex so we don't log a half-updated string.
  char date_time_snapshot[50];
  if (xSemaphoreTake(date_time_mutex, portMAX_DELAY) == pdTRUE)
  {
    strncpy(date_time_snapshot, date_time, sizeof(date_time_snapshot) - 1);
    date_time_snapshot[sizeof(date_time_snapshot) - 1] = '\0';
    xSemaphoreGive(date_time_mutex);
  }
  double r1, r2;
  get_readings(&r1, &r2); // consistent, lock-protected copy of the load-cell values

  myFile.print(date_time_snapshot);
  myFile.print(",");
  myFile.print(final_weight);
  myFile.print(",");
  myFile.print(barcode_data);
  myFile.print(",");
  myFile.print(current_weight_disp);
  myFile.print(",");
  myFile.print(coefficient);
  myFile.print(",");
  myFile.print(r1);
  myFile.print(",");
  myFile.print(r2);
  myFile.println();
  bool ok = (myFile.getWriteError() == 0); // detect write errors (e.g. card pulled mid-write)
  myFile.close();
  return ok;
}


//*-------------------------------------------------------------*//
//*-------COMMAND TO APPEND DATA AFTER PRESSING BUTTON----------*//
//*-------------------------------------------------------------*//



void append_data_to_log()
{
  bool saved = false;

  // Confirm the card is mounted AND the append actually succeeded before
  // telling the operator the data is saved. In marine conditions the card can
  // drop out from vibration/condensation, so a false "saved" message would lose
  // data silently.
  if(!SD.begin())
  {
    Serial.println("Card Mount Failed");
    xEventGroupSetBits(scales_flags, SD_CARD_ERROR);
  }
  else
  {
    saved = appendFile(SD, "/log.csv");
    if (saved)
    {
      xEventGroupClearBits(scales_flags, SD_CARD_ERROR);
      readFile(SD, "/log.csv");
    }
    else
    {
      xEventGroupSetBits(scales_flags, SD_CARD_ERROR);
    }
  }

  u8g2. firstPage ( ) ;
  do
  {
    u8g2.setFont(u8g2_font_t0_16b_tf);
    if (saved)
    {
      u8g2.setCursor(15, 15);
      u8g2.print("DATA HAS");
      u8g2.setCursor(15, 40);
      u8g2.print("BEEN SAVED :)");
    }
    else
    {
      u8g2.setCursor(15, 15);
      u8g2.print("SAVE FAILED");
      u8g2.setCursor(15, 40);
      u8g2.print("CHECK SD :(");
    }
    vTaskDelay(100 / portTICK_PERIOD_MS);
  }
  while ( u8g2.nextPage() );
}

//*-------------------------------------------------------------*//
//*---------------SHOW SD TYPE AND SD SIZE----------------------*//
//*-------------------------------------------------------------*//

void test_SD_type_size()
{  
  uint8_t cardType = SD.cardType();
  
  if(cardType == CARD_NONE)
  {
    Serial.println("No SD card attached");
    return;
  }

  Serial.print("SD Card Type: ");
  if(cardType == CARD_MMC)
  {
    Serial.println("MMC");
  } 
  else if(cardType == CARD_SD)
  {
    Serial.println("SDSC");
  } 
  else if(cardType == CARD_SDHC)
  {
    Serial.println("SDHC");
  } 
  else 
  {
    Serial.println("UNKNOWN");
  }

  uint64_t cardSize = SD.cardSize() / (1024 * 1024);
  Serial.printf("SD Card Size: %lluMB\n", cardSize);
  Serial.println(); 
}



//***************************************************************//
//*----------------STATIC DISPLAY FUNCTIONS----------------------//
//***************************************************************//

//*-------------------------------------------------------------*//
//*--------------------FIRST INFO MASSAGE-----------------------*//
//*-------------------------------------------------------------*//


void start_page()
{
  u8g2. firstPage ( ) ;
  do
  {
    u8g2.setFont(u8g2_font_t0_16b_tf);
    u8g2.setCursor(10, 15);
    u8g2.print("Digital Marine");
    u8g2.setFont(u8g2_font_t0_16b_tf);
    u8g2.setCursor(15, 30);
    u8g2.print("Balances 100g");
    u8g2.setFont(u8g2_font_fivepx_tr);
    u8g2.setCursor(5, 45);
    u8g2.print("Version 1.1 beta. 10.01.2023");
    u8g2.setFont(u8g2_font_fivepx_tr);
    u8g2.setCursor(50, 53);
    u8g2.print("");
    u8g2.setFont(u8g2_font_fivepx_tr);
    u8g2.setCursor(25, 61);
    u8g2.print("t.me/coreblogger");
  }
  while ( u8g2.nextPage() );
}


//*-------------------------------------------------------------*//
//*-------------------SECOND INFO MASSAGE-----------------------*//
//*-------------------------------------------------------------*//


void second_page()
{
  // Bound the wait so a faulted or disconnected load cell cannot stall this
  // task forever. ~30 s at 200 ms/iteration. On timeout, flag the error and
  // return so the flag-based task coordination can proceed / show the fault.
  const uint32_t MAX_ITERATIONS = 150;
  uint32_t iterations = 0;

  while (reading1 < 35000 && reading2 < 35000)
  {
    if (++iterations > MAX_ITERATIONS)
    {
      xEventGroupSetBits(scales_flags, READING1_OOR_ERROR);
      return;
    }
    u8g2. firstPage ( ) ;
    do
    {
      u8g2.setFont(u8g2_font_scrum_tf);
      u8g2.setCursor(15, 15);
      u8g2.print("Please, place");
      //u8g2.setFont(u8g2_font_scrum_tf);
      u8g2.setCursor(10, 30);
      u8g2.print(COMPENSATION_WEIGHT);
      //u8g2.setFont(u8g2_font_scrum_tf);
      u8g2.setCursor(15, 30);
      u8g2.print("      weight on");
      //u8g2.setFont(u8g2_font_scrum_tf);
      u8g2.setCursor(15, 45);
      u8g2.print("the both cells");
      //u8g2.setFont(u8g2_font_scrum_tf);
      u8g2.setCursor(40, 60);
      u8g2.print("<- and press");
      u8g2.setFont(u8g2_font_fivepx_tr);
      u8g2.setCursor(0, 64);
      u8g2.print("CALIBRATE");
      vTaskDelay(200 / portTICK_PERIOD_MS);
    }
    while ( u8g2.nextPage() );
  }
  
}

//*-------------------------------------------------------------*//
//*---------------PART OF MEDIAN SORT FUNCTION------------------*//
//*-------------------------------------------------------------*//

int cmpfunc (const void * a, const void * b) 
{
   double da = *(const double*)a;
   double db = *(const double*)b;
   return (da > db) - (da < db); // avoids truncating sub-1.0 differences to 0
}