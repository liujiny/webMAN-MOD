#ifdef OVERCLOCKING
// (C) 2025 by Chattrapat Sangmanee for the overclocking code
// https://github.com/aomsin2526

static bool pergame_overclocking = false;
static volatile u32 oc_lock = 0;

static void oc_acquire(void)
{
	u32 tmp;
	u32 one = 1;
	while(1)
	{
		asm volatile(
			"1: lwarx  %0, 0, %1\n"
			"   cmpwi  %0, 0\n"
			"   bne-   2f\n"
			"   stwcx. %2, 0, %1\n"
			"   bne-   1b\n"
			"   isync\n"
			"2:\n"
			: "=&r"(tmp)
			: "b"(&oc_lock), "r"(one)
			: "cc", "memory"
		);
		if(tmp == 0) break;
		sys_timer_usleep(50000);
	}
}

static void oc_release(void)
{
	asm volatile("lwsync" ::: "memory");
	oc_lock = 0;
}

typedef union
{
	struct
	{
		uint8_t  junk0;
		uint8_t  junk1;
		uint8_t  mul2; // vram clock2
		uint8_t  junk2;
		
		uint8_t  junk3;
		uint8_t  junk4;
		uint8_t  mul; // vram/core clock
		uint8_t  junk5;
	};

	uint64_t value;
} clock_s;

#define GPU_CORE_CLOCK		0x28000004028
#define GPU_VRAM_CLOCK		0x28000004010
#define GPU_VRAM_CLOCK2		0x28000004020

// Enforce In-order Execution of I/O
#define eieio()                \
	{                          \
		asm volatile("eieio"); \
		asm volatile("sync");  \
	}

static int get_rsxclock(u64 clock_address) // clock_address = GPU_CORE_CLOCK or GPU_VRAM_CLOCK
{
	clock_s clock;
	clock.value = lv1_peek_cobra(clock_address);
	if(clock.value == 0xFFFFFFFF80010003ULL)
		return 0;
	if(clock_address == GPU_CORE_CLOCK)
		return 50 * (int)clock.mul;
	if(clock_address == GPU_VRAM_CLOCK)
		return 25 * (int)clock.mul;
	if(clock_address == GPU_VRAM_CLOCK2)
		return 25 * (int)clock.mul2;
	return 0;
}

static void overclock_unlocked(u16 mhz, u8 gpu)
{
	if(BETWEEN(300, mhz, 1200))
	{
		u64 clock_address = (gpu == 1) ? GPU_VRAM_CLOCK : (gpu == 2) ? GPU_VRAM_CLOCK2 : GPU_CORE_CLOCK;

		clock_s clock;
		clock.value = lv1_peek_cobra(clock_address);

		if (clock.value == 0xFFFFFFFF80010003ULL) // if cfw syscalls are disabled
			return;

		if(gpu == 0)
		{
			if(!BETWEEN(6, clock.mul, 24)) return; // sanity check: 300-1200 MHz

			u8 target_mul = (u8)(mhz / 50); // GPU Core Clock speed (50 MHz step)
			bool up = (target_mul > clock.mul);
			while (clock.mul != target_mul)
			{
				sys_timer_usleep(125000); // 1/8 sec = 125ms
				clock.mul += up ? 1 : -1;
				lv1_poke_cfw(GPU_CORE_CLOCK, clock.value);
				eieio();
			}
		}
		else // apply vram frequency slowly in 25mhz step, wait, repeat until reach target
		{
			u8 target_mul = (u8)(mhz / 25);

			if(gpu == 1)
			{
				if(!BETWEEN(12, clock.mul, 48)) return; // sanity check: 300-1200 MHz

				bool up = (target_mul > clock.mul);
				while (clock.mul != target_mul)
				{
					sys_timer_usleep(125000); // 1/8 sec = 125ms

					// overclock VRAM Clock Speed (original)
					clock.mul += up ? 1 : -1;
					lv1_poke_cfw(GPU_VRAM_CLOCK, clock.value);

					eieio();
				}
			}
			if(gpu == 2)
			{
				if(!BETWEEN(12, clock.mul2, 48)) return; // sanity check: 300-1200 MHz

				bool up = (target_mul > clock.mul2);
				while (clock.mul2 != target_mul)
				{
					sys_timer_usleep(125000); // 1/8 sec = 125ms

					// overclock VRAM Clock 2 Speed (new address found by aomsin2526)
					clock.mul2 += up ? 1 : -1;

					lv1_poke_cfw(GPU_VRAM_CLOCK2, clock.value);

					eieio();
				}
			}
		}
	}
}

static void overclock(u16 mhz, u8 gpu)
{
	oc_acquire();
	overclock_unlocked(mhz, gpu);
	oc_release();
}
////

static void set_rsxclocks(u8 gpu_core, u8 gpu_vram)
{
	oc_acquire();

	u16 core_mhz = (u16)(50 * (int)(gpu_core));
	if(BETWEEN(300, core_mhz, 1200))
	{
		int core_before = get_rsxclock(GPU_CORE_CLOCK);
		overclock_unlocked(core_mhz, 0);
		if(core_before && (core_before != (int)core_mhz))
			sys_timer_usleep(200000); // let core PLL settle before ramping VRAM PLLs
	}

	u16 vram_mhz = (u16)(25 * (int)(gpu_vram));
	if(BETWEEN(300, vram_mhz, 1200))
	{
		clock_s clock1, clock2;
		clock1.value = lv1_peek_cobra(GPU_VRAM_CLOCK);
		clock2.value = lv1_peek_cobra(GPU_VRAM_CLOCK2);

		if((clock1.value != 0xFFFFFFFF80010003ULL) && (clock2.value != 0xFFFFFFFF80010003ULL) &&
		   BETWEEN(12, clock1.mul, 48) && BETWEEN(12, clock2.mul2, 48))
		{
			u8 target_mul = gpu_vram;
			while((clock1.mul != target_mul) || (clock2.mul2 != target_mul))
			{
				sys_timer_usleep(125000); // 1/8 sec = 125ms per 25 MHz lockstep

				if(clock1.mul != target_mul)
				{
					clock1.mul += (target_mul > clock1.mul) ? 1 : -1;
					lv1_poke_cfw(GPU_VRAM_CLOCK, clock1.value);
					eieio();
				}
				if(clock2.mul2 != target_mul)
				{
					clock2.mul2 += (target_mul > clock2.mul2) ? 1 : -1;
					lv1_poke_cfw(GPU_VRAM_CLOCK2, clock2.value);
					eieio();
				}
			}
		}
	}

	pergame_overclocking = false;
	oc_release();
}

static void show_rsxclock(char *msg)
{
	if(get_rsxclock(GPU_CORE_CLOCK))
	{
		sprintf(msg, "GPU: %i Mhz | VRAM: %i/%i Mhz", get_rsxclock(GPU_CORE_CLOCK), get_rsxclock(GPU_VRAM_CLOCK), get_rsxclock(GPU_VRAM_CLOCK2)); show_msg(msg);
	}
}
#endif //#ifdef OVERCLOCKING

#ifdef FIX_CLOCK
static int sysSetCurrentTime(u64 sec, u64 nsec)
{
	system_call_2(146, (u32)sec, (u32)nsec);
	return_to_user_prog(int);
}

static int sys_ss_secure_rtc(u64 time)
{
	system_call_4(0x362, 0x3003, time / 1000000, 0, 0);
	return_to_user_prog(int);
}

static int sysGetCurrentTime(u64 *sec, u64 *nsec)
{
	system_call_2(145,(u32)sec, (u32)nsec);
	return_to_user_prog(int);
}

static int sys_time_get_rtc(u64 *real_time_clock)
{
	system_call_1(119, (u32)real_time_clock);
	return_to_user_prog(int);
}

static void fix_clock(char *newDate)
{
	#define DATE_2000_01_01		0x00E01D003A63A000ULL
	#define DATE_1970_01_01		0x00DCBFFEFF2BC000ULL

	u64 clock, diff;
	u64 sec, nsec;
	u64 currentTick;

	u64 patchedDate;

	static int (*_cellRtcGetCurrentTick)(u64 *pTick) = NULL;
	static int (*_cellRtcSetCurrentTick)(u64 *pTick) = NULL;
	static xsetting_8B69F85A_class*(*xSettingDateGetInterface)(void) = NULL;

	_cellRtcGetCurrentTick = getNIDfunc("cellRtc", 0x9DAFC0D9, 0);
	_cellRtcSetCurrentTick = getNIDfunc("cellRtc", 0xEB22BB86, 0);
	xSettingDateGetInterface = getNIDfunc("xsetting", 0x8B69F85A, 0);

	CellRtcDateTime rDate;

	u8 mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31}; u16 ndays;

	if(!newDate)
	{
		patchedDate = FIX_CLOCK_DATE;
	}
	else if((newDate[0] == '2') && (newDate[1] == '0') && (newDate[4] == '-') && (newDate[7] == '-')) // 2024-12-24 hh:mm:ss
	{
		const u64 msDAY = 86400000000ULL;
		const u64 msHOUR = 3600000000ULL;
		const u64 msMINUTE = 60000000ULL;
		const u64 msSECOND =  1000000ULL;

		newDate[4] = newDate[7] = newDate[10] = '\0';
		rDate.year = val(newDate); ndays = 120 + (int)((rDate.year - 2001) / 4); // leap days
		rDate.month = val(newDate + 5); for(u8 i = 0; i < rDate.month - 1; i++) ndays +=  mdays[i]; // year days
		rDate.day = val(newDate + 8); 
		patchedDate = ((rDate.year * 365) + rDate.day + ndays) * msDAY;
		if((newDate[13] == ':') && (newDate[16] == ':'))
		{
			newDate[13] = newDate[16] = newDate[20] = '\0';
			rDate.hour   = val(newDate + 11); patchedDate += rDate.hour   * msHOUR; patchedDate -= (20) * msHOUR;
			rDate.minute = val(newDate + 14); patchedDate += rDate.minute * msMINUTE;
			rDate.second = val(newDate + 17); patchedDate += rDate.second * msSECOND;
		}
	}
	else
	{
		patchedDate = convertH(newDate);
		if(patchedDate < DATE_2000_01_01) {patchedDate = FIX_CLOCK_DATE; newDate = NULL;}
	}

	///////////
	u64 a1, a2;
	{ system_call_4(0x362, 0x3002, 0, (u64)(u32)&a1, (u64)(u32)&a2); }
	_cellRtcGetCurrentTick(&currentTick);

	if((currentTick < FIX_CLOCK_DATE) || newDate)
	{
		_cellRtcSetCurrentTick(&patchedDate);
		sysGetCurrentTime(&sec, &nsec);
		sys_time_get_rtc(&clock);
		diff = sec - clock;
		xSettingDateGetInterface()->SaveDiffTime(diff);
	}

	u64 timedata = patchedDate - DATE_2000_01_01;
	
	if(!a1)
		sys_ss_secure_rtc(timedata);

	{ system_call_4(0x362, 0x3002, 0, (u64)(u32)&a1, (u64)(u32)&a2); }
	_cellRtcGetCurrentTick(&currentTick);
	u64 result_time2 = (currentTick - DATE_2000_01_01);

	u64 rtc_clock = (a1 * 1000000) + DATE_2000_01_01;

	if(rtc_clock < currentTick)
	{
		sys_ss_secure_rtc(result_time2);
	}
	else if(rtc_clock > currentTick)
	{
		sysSetCurrentTime(((rtc_clock - DATE_1970_01_01) / 1000000), 0);
		sysGetCurrentTime(&sec, &nsec);
		sys_time_get_rtc(&clock);
		diff = sec - clock;
		xSettingDateGetInterface()->SaveDiffTime(diff);
	}
}

static void update_clock_from_server_time(char *data)
{
	char url[80];
	#ifdef ENGLISH_ONLY
	strcpy(url, "http://ps3.aldostools.org/date.php");
	#else
	language("DATE_URL", url, "http://ps3.aldostools.org/date.php"); // get custom URL for /fixclock.ps3
	#endif
	if(get_server_data(url, data, 250))
	{
		fix_clock(data);
	}
}
#endif