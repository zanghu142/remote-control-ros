// Copyright (c) 2026.
#include "Console/RtcConsoleSettings.h"

URtcConsoleSettings::URtcConsoleSettings()
{
	DeviceSlots = {TEXT("car_1"), TEXT("car_2"), TEXT("car_3"), TEXT("car_4")};
}

void URtcConsoleSettings::NormalizeSlots()
{
	static const TCHAR* Defaults[] = {TEXT("car_1"), TEXT("car_2"), TEXT("car_3"), TEXT("car_4")};
	DeviceSlots.SetNum(4);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		if (DeviceSlots[Index].IsEmpty())
		{
			DeviceSlots[Index] = Defaults[Index];
		}
	}
}
