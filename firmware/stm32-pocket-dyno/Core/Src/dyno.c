#include "dyno.h"
#include "esc_pwm.h"
#include <stdlib.h>
#include <string.h>

/* 原菜单只改变本次上电的参数；复位后加载 Flash 中的初值。 */
static float sensitivity=6936.23f, max_current=100.0f, shunt_ohm=0.00025f;
static uint32_t pwm_min=1000, pwm_max=2000;
static bool ina_online, adc_online, running, timer_started;
static uint32_t start_ms;
static float baseline_mv;
static ElectricalSample electrical;
static enum { COMMAND, INDEX, VALUE, TCMD } menu;
static char line[32];
static unsigned used, selected;
static bool bad;             /* T= 行整行作废标记（遇到非法字符时置位） */
static float throttle_cmd;   /* 收到的 T= 值（0~100），本板无油门输出，仅记录 */
static const char ready_text[]="System Ready. CMD: '1'=Start, '0'=Stop, '2'=Reset, '3'=Tare, '4'=Settings, 'T='=Throttle\r\n";

static void set_running(bool on)
{
    running=on;
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_2, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    if (on && !timer_started) {
        start_ms=HAL_GetTick();
        timer_started=true;
    }
}

static void show_menu(void)
{
    Dyno_Print("Checking......\r\n");
    HAL_Delay(200);
    Dyno_Print("\r\n--- Variable Settings ---\r\n");
    Dyno_Print("1. AD7190 Sensitivity: %.2f\r\n", sensitivity);
    Dyno_Print("2. PWM Min (us): %lu\r\n", (unsigned long)pwm_min);
    Dyno_Print("3. PWM Max (us): %lu\r\n", (unsigned long)pwm_max);
    Dyno_Print("4. INA228 Max Current: %.1f A\r\n", max_current);
    Dyno_Print("5. INA228 R_Shunt: %.6f Ohm\r\n", shunt_ohm);
    Dyno_Print("-------------------------\r\nType index (1-5) to edit, or 's' to exit.\r\n");
    Dyno_Print("Last T cmd: %.1f %%\r\n", throttle_cmd);
    used=0;
    menu=INDEX;
}

static bool tare(void)
{
    uint32_t raw;
    if (!AD7190_Average(8, &raw)) return false;
    baseline_mv=AD7190_Millivolts(raw);
    return true;
}

static void save_value(void)
{
    float value=(float)atof(line);
    switch (selected) {
    case 1: sensitivity=value; break;
    case 2: pwm_min=(uint32_t)atoi(line); break;
    case 3: pwm_max=(uint32_t)atoi(line); break;
    case 4: max_current=value; break;
    case 5: shunt_ohm=value; break;
    }
    if (selected>=4) ina_online=INA228_Init(shunt_ohm,max_current);
    Dyno_Print("\r\nSaved: %s\r\n",line);
    HAL_Delay(500);
    show_menu();
}

static void command(int ch)
{
    if (menu == COMMAND) {
        /*
         * 上位机油门模块发的是 `T=45.0\n`（20 Hz 连发）。
         * 必须在这里吞掉，否则 'T' 后面的 '4' 会被当成"进设置菜单"、
         * '5' 当成"选第 5 项"、'0'+回车就把标定值改成 0 —— 会毁标定。
         */
        if (ch == 'T' || ch == 't') {
            used = 0;
            bad  = false;
            menu = TCMD;
            return;
        }
        switch (ch) {
        case '0': set_running(false); break;
        case '1': set_running(true); break;
        case '2':
            Dyno_Print("System Rebooting...\r\n");
            Dyno_Flush();
            NVIC_SystemReset();
            break;
        case '3':
            if (tare()) Dyno_Print("Tare OK: Base=%.3f mV\r\n",baseline_mv);
            break;
        case '4': case 's': case 'S':
            set_running(false);
            show_menu();
            break;
        }
    } else if (menu == TCMD) {
        /*
         * 收到 T= 之后一路吃到换行；20 Hz 连发，所以这里**不能打印任何东西**。
         *
         * 关键教训：早期版本把 '=' 当非法字符、并立即退回 COMMAND，
         * 结果 "T=45.0" 里的 '4' 落进命令解析 -> 进设置菜单，遥测直接断流
         * （P4 上表现成 NO DATA）。所以：
         *   1) '=' 和空白是分隔符，跳过
         *   2) 出现其它非法字符时**只标记整行作废，仍然吞到换行**
         *      绝不能中途退回命令态，否则后半行会被当成单字符命令执行
         */
        if (ch == '\r' || ch == '\n') {
            line[used] = '\0';
            if (!bad && used) {
                float v = (float)atof(line);
                if (v < 0.0f) v = 0.0f;
                if (v > 100.0f) v = 100.0f;
                throttle_cmd = v;
                ESC_SetThrottle(v);   /* 交给 esc_pwm 做斜率限制 + 输出 */
            }
            used = 0;
            bad  = false;
            menu = COMMAND;
            return;
        }
        if (ch == '=' || ch == ' ' || ch == '\t' || ch == ':') {
            return;                   /* 分隔符：跳过 */
        }
        if ((ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '+') {
            if (used < sizeof line - 1) line[used++] = (char)ch;   /* 不回声 */
            return;
        }
        bad = true;                   /* 整行作废，但继续吞到换行 */
        return;
    } else if (menu == INDEX) {
        if (ch=='s' || ch=='S') {
            menu=COMMAND;
            Dyno_Print("\r\nExiting settings...\r\n%s",ready_text);
        } else if (ch>='1' && ch<='5') {
            selected=(unsigned)(ch-'0');
            menu=VALUE;
            used=0;
            Dyno_Print("\r\n[%d] Selected. Input new value and PRESS ENTER:\r\n> ",(int)selected);
        }
    } else if (ch=='\r' || ch=='\n') {
        line[used]='\0';
        if (!used) Dyno_Print("\r\nValue empty. Try again:\r\n> ");
        else if (line[1]=='\0' && (line[0]=='s' || line[0]=='S')) {
            menu=COMMAND;
            Dyno_Print("\r\nExiting settings...\r\n%s",ready_text);
        } else save_value();
    } else if (ch==8 || ch==127) {
        if (used) { --used; Dyno_Print("\b \b"); }
    } else if (used<sizeof line-1) {
        line[used++]=(char)ch;
        Dyno_Print("%c",ch);
    }
}

static void sample(void)
{
    /*
     * 油门不再来自输入捕获（PE9 已改成 PWM 输出），直接上报电调实际输出值。
     * 这样遥测里的 Throttle 和真正打到电调上的信号是一致的。
     */
    float throttle = ESC_GetOutput();
    float thrust=0.0f;
    if (ina_online) INA228_Read(&electrical);
    else electrical=(ElectricalSample){0};
    if (adc_online) {
        uint32_t raw;
        if (AD7190_Average(1,&raw) && raw!=0 && raw!=0xffffff) {
            /* 去皮后的毫伏差经标定系数换算为千克，再按 9.81 换算为牛顿。 */
            thrust=(AD7190_Millivolts(raw)-baseline_mv)*sensitivity/1000.0f*9.81f;
            if (thrust<0) thrust=0;
        } else AD7190_Reset();
    }
    Dyno_Print("Time= %.3f Thrust= %.3f Throttle= %.1f Power= %.2f Voltage= %.2f Current= %.2f\r\n",
               (HAL_GetTick()-start_ms)/1000.0f,thrust,throttle,electrical.power,
               electrical.voltage,electrical.current);
}

void Dyno_Run(void)
{
    HAL_GPIO_TogglePin(GPIOB, GPIO_PIN_2);

    /*
     * 最先启动电调 PWM：上电即持续输出 1000 us（0%），
     * 电调解锁靠的就是开机这段时间的 0%，所以别拖到后面再初始化。
     */
    ESC_Init();

    Dyno_Print("\r\n==== Pocket Dyno System V2.1 (Configurable) ====\r\n");
    HAL_Delay(500);
    ina_online=INA228_Init(shunt_ohm,max_current);
    Dyno_Print("%s\r\n",ina_online ? "INA228 Init OK" : "INA228 init FAIL (Not Connected)");
    adc_online=AD7190_Init();
    Dyno_Print("%s\r\n",adc_online ? "AD7190 Init OK" : "AD719x init FAIL (Not Connected)");
    if (adc_online) {
        if (!AD7190_SelectChannel()) Dyno_Print("Select channel FAIL\r\n");
        if (!AD7190_Calibrate(4)) Dyno_Print("Zero Cal FAIL\r\n");
        else if (!AD7190_Calibrate(5)) Dyno_Print("Full Cal FAIL\r\n");
        else Dyno_Print("Cal OK\r\n");
        if (tare()) Dyno_Print("Base Line: %.3f mV\r\n", baseline_mv);
        else Dyno_Print("ContAvg FAIL\r\n");
    }
    HAL_Delay(200);
    Dyno_Print("%s",ready_text);
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_2,GPIO_PIN_RESET);
    uint32_t last=0;
    uint32_t key_changed_at = HAL_GetTick();
    bool key_raw = false, key_pressed = false;
    for (;;) {
        int ch;
        while ((ch=Dyno_GetChar())>=0) command(ch);

        /*
         * 电调斜坡 + 超时看门狗必须在下面那个 continue 之前跑，
         * 否则一进设置菜单就停止更新——油门会卡在最后的值上。
         */
        ESC_Update();

        if (menu!=COMMAND) continue;
        /* 按键电平稳定 20 ms 后确认状态，长按期间继续处理 USB 和采样。 */
        bool key_now = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_0) == GPIO_PIN_SET;
        uint32_t now = HAL_GetTick();
        if (key_now != key_raw) {
            key_raw = key_now;
            key_changed_at = now;
        }
        if (key_raw != key_pressed && now - key_changed_at >= 20U) {
            key_pressed = key_raw;
            if (key_pressed) {
                set_running(!running);
                Dyno_Print("%s\r\n", running ? ">>> STARTED <<<" : ">>> STOPPED <<<");
            }
        }
        if (running && HAL_GetTick()-last>=20) {
            last=HAL_GetTick();
            sample();
        }
    }
}

