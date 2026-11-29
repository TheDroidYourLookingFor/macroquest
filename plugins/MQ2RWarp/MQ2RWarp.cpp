// MQ2RWarp.cpp :: Warp, Fade, Zome, and Gate functions
// v1.00 :: TheDroidUrLookingFor - 06/05/2024
// -- Updated code to compile on latest version of MQ
// -- Wrote an AoB scan to find MoveLocalPlayerToSafeCoords
// -- Wrote an AoB scan to find DoTheZone
// -- Added a command to update offsets on the fly.
//
#include <mq/Plugin.h>
#include <Psapi.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <filesystem>
#include <sstream>
#include <string>

PreSetup("MQ2RWarp");
PLUGIN_VERSION(0.1);

#undef ExactLocation
#undef zWarp
#undef DoWarp
#undef Warp
#undef SafeYLoc
#undef SafeXLoc
#undef SafeZLoc
#undef GateBind
#undef ZoneShift
#undef ZoneToGoTo

DWORD BASE_ADDRESS = EQGameBaseAddress;
// SafeY/X/Z are RVAs (offsets from BASE_ADDRESS) pointing to the global
// floats EQ writes its per-zone safe-coords into. The values below are
// fallback defaults from the original client build the plugin was written
// against; AoBScan() overwrites them at runtime by reading the FLD
// instructions in MoveLocalPlayerToSafeCoords' prologue.
DWORD ADDRESS_SAFE_Y = 0x9DFB3C;
DWORD ADDRESS_SAFE_X = 0x9DFB40;
DWORD ADDRESS_SAFE_Z = 0x9DFB44;

DWORD CDisplay__MoveLocalPlayerToSafeCoords = 0x0;
DWORD LocalCEverQuest__DoTheZone = 0x0;
char gLastRecordedZone[128] = { 0 };
int gSafeLocationWaitPulses = 0;
constexpr const char* kSafeLocationsSection = "SafeLocations";
DWORD gLastSafeLocationSaveError = ERROR_SUCCESS;

// Function prototypes
bool AoBScan();
VOID DoAoBScan(PSPAWNINFO pChar, PCHAR szLine);
VOID DoShowOffsets(PSPAWNINFO pChar, PCHAR szLine);
VOID DoWarp(float y, float x, float z);
VOID Warp(PSPAWNINFO pChar, PCHAR szLine);
VOID zWarp(PSPAWNINFO pChar, PCHAR szLine);
VOID ExactLocation(PSPAWNINFO pChar, PCHAR szLine);
VOID GateBind(PSPAWNINFO pChar, PCHAR szLine);
VOID ZoneShift(PSPAWNINFO pChar, PCHAR szLine);
VOID doFade(PSPAWNINFO pChar, PCHAR szLine);
VOID waypoint(PSPAWNINFO pChar, PCHAR szLine);
VOID SafeLocationCommand(PSPAWNINFO pChar, PCHAR szLine);

struct SafeLocation
{
	float y = 0.0f;
	float x = 0.0f;
	float z = 0.0f;
};

bool LoadRecordedSafeLocation(PZONEINFO zone, SafeLocation& location);
bool SaveRecordedSafeLocation(PZONEINFO zone, bool overwrite);
bool RecordCurrentZoneSafeLocation(bool announce);
void TrackCurrentZone();

VOID ExactLocation(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar)
		return;
	CHAR LocMsg[MAX_STRING] = { 0 };
	sprintf_s(LocMsg, "Your location is %3.6f, %3.6f, %3.6f", pChar->Y, pChar->X, pChar->Z);
	WriteChatColor(LocMsg);
}

VOID zWarp(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar)
		return;
	CHAR Z[MAX_STRING] = { 0 };
	GetArg(Z, szLine, 1);
	float MyY = pChar->Y;
	float MyX = pChar->X;

	if (Z[0] == 0) {
		WriteChatColor("Usage: /zwarp <dist>", CONCOLOR_RED);
		return;
	}

	float NewZ = pChar->Z + (FLOAT)atof(Z);
	DoWarp(MyY, MyX, NewZ);
}

VOID Warp(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar)
		return;
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0)
	{
		AoBScan();
	}
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0) {
		WriteChatColor("[MQ2RWarp] AoB scan failed (MLPTSC offset = 0); aborting. Run /aobscan after entering a zone.", CONCOLOR_RED);
		return;
	}
	static float LastY, LastX, LastZ;
	static bool sHaveWarped = false;
	bRunNextCommand = TRUE;
	PSPAWNINFO psTarget = NULL;
	PZONEINFO Zone = (PZONEINFO)pZoneInfo;
	CHAR command[MAX_STRING] = { 0 };
	CHAR Y[MAX_STRING] = { 0 };
	CHAR X[MAX_STRING] = { 0 };
	CHAR Z[MAX_STRING] = { 0 };

	GetArg(command, szLine, 1);
	GetArg(Y, szLine, 2);
	GetArg(X, szLine, 3);
	GetArg(Z, szLine, 4);

	if (_stricmp(command, "succor") != 0 && _stricmp(command, "loc") != 0 &&
		_stricmp(command, "last") != 0 && _stricmp(command, "target") != 0 &&
		_stricmp(command, "dir") != 0 && _stricmp(command, "t") != 0 && _stricmp(command, "s") != 0 &&
		_stricmp(command, "safe") != 0 && _stricmp(command, "wp") != 0) {
		WriteChatColor("Usage: /warp <succor|safe|last|loc <y x z>|dir <dist>|target [id]|wp name>", CONCOLOR_RED);
		return;
	}

	if (!_stricmp(command, "target") || !_stricmp(command, "t")) {
		// Optional 2nd argument: spawn ID. If provided, warp to that spawn's
		// location; otherwise fall back to the player's current target.
		if (Y[0] != 0) {
			DWORD targetID = (DWORD)atoi(Y);
			if (targetID == 0) {
				WriteChatColor("Invalid target ID. Usage: /warp target [spawnID]", CONCOLOR_RED);
				return;
			}
			psTarget = (PSPAWNINFO)GetSpawnByID(targetID);
			if (!psTarget) {
				CHAR szErr[MAX_STRING] = { 0 };
				sprintf_s(szErr, "No spawn found with ID %lu.", targetID);
				WriteChatColor(szErr, CONCOLOR_RED);
				return;
			}
			CHAR szInfo[MAX_STRING] = { 0 };
			sprintf_s(szInfo, "Warping to spawn ID %lu (%s).", targetID, psTarget->Name);
			WriteChatColor(szInfo, COLOR_PURPLE);
		}
		else {
			if (pTarget) {
				psTarget = (PSPAWNINFO)pTarget;
			}
			if (!psTarget) {
				WriteChatColor("You must have a target (or pass a spawn ID) for /warp target.", CONCOLOR_RED);
				return;
			}
		}
		float TargetZ = (float)psTarget->Z;
		float TargetY = (float)psTarget->Y;
		float TargetX = (float)psTarget->X;
		LastY = TargetY;
		LastX = TargetX;
		LastZ = TargetZ;
		sHaveWarped = true;
		DoWarp(TargetY, TargetX, TargetZ);
	}
	else if (!_stricmp(command, "succor") || !_stricmp(command, "s")) {
		if (!pCharSpawn) {
			WriteChatColor("[MQ2RWarp] pCharSpawn is null; can't succor.", CONCOLOR_RED);
			return;
		}
		static float north = 0;
		((PSPAWNINFO)pCharSpawn)->Heading = north;
		DWORD MLPTSC = CDisplay__MoveLocalPlayerToSafeCoords;
		__asm call dword ptr[MLPTSC];
		return;
	}
	else if (!_stricmp(command, "safe")) {
		SafeLocation location;
		if (!LoadRecordedSafeLocation((PZONEINFO)pZoneInfo, location)) {
			RecordCurrentZoneSafeLocation(false);
			if (!LoadRecordedSafeLocation((PZONEINFO)pZoneInfo, location)) {
				WriteChatColor("[MQ2RWarp] No safe location has been recorded for this zone.", CONCOLOR_RED);
				return;
			}
		}
		LastY = location.y;
		LastX = location.x;
		LastZ = location.z;
		sHaveWarped = true;
		DoWarp(location.y, location.x, location.z);
	}
	else if (!_stricmp(command, "loc")) {
		if (Y[0] == 0 || X[0] == 0 || Z[0] == 0) {
			WriteChatColor("You must provide <y> <x> <z> if going to a location.", CONCOLOR_RED);
			return;
		}
		LastY = (float)atof(Y);
		LastX = (float)atof(X);
		LastZ = (float)atof(Z);
		sHaveWarped = true;
		DoWarp(LastY, LastX, LastZ);
	}
	else if (!_stricmp(command, "last")) {
		if (!sHaveWarped) {
			WriteChatColor("You must have warped before to use this command!", CONCOLOR_RED);
			return;
		}
		DoWarp(LastY, LastX, LastZ);
	}
	else if (!_stricmp(command, "dir")) {
		if (Y[0] == 0) {
			WriteChatColor("You MUST provide <dist> if going in your current direction.", CONCOLOR_RED);
			return;
		}
		constexpr FLOAT kHeadingToRadians = 0.0122718463f; // 2*pi / 512 EQ heading units
		FLOAT angle = (FLOAT)(pChar->Heading * kHeadingToRadians);
		FLOAT dist = (FLOAT)atof(Y);
		DoWarp(pChar->Y + (FLOAT)(dist * cos(angle)), pChar->X + (FLOAT)(dist * sin(angle)), pChar->Z);
	}
	else {
		CHAR szLoc[MAX_STRING] = { 0 };
		CHAR szName[MAX_STRING] = { 0 };
		CHAR WaypointsINI[MAX_STRING] = { 0 };
		CHAR szDestWarpX[MAX_STRING] = { 0 };
		CHAR szDestWarpY[MAX_STRING] = { 0 };
		CHAR szDestWarpZ[MAX_STRING] = { 0 };
		CHAR szMsg[MAX_STRING] = { 0 };

		sprintf_s(WaypointsINI, "%s\\waypoints.ini", gPathMQRoot);
		GetArg(szName, szLine, 2);

		if (!_strnicmp(szName, "", 1)) {
			WriteChatColor("You didn't specify a waypoint.", COLOR_LIGHTGREY);
		}
		else if (!Zone) {
			WriteChatColor("[MQ2RWarp] Zone information is unavailable; waypoint cancelled.", CONCOLOR_RED);
		}
		else {
			GetPrivateProfileString(Zone->ShortName, szName, "", szLoc, MAX_STRING, WaypointsINI);

			if (!_strnicmp(szLoc, "", 1)) {
				sprintf_s(szMsg, "Waypoint \'%s\' does not exist.", szName);
				WriteChatColor(szMsg, COLOR_LIGHTGREY);
			}
			else {
				GetArg(szDestWarpX, szLoc, 2);
				GetArg(szDestWarpY, szLoc, 1);
				GetArg(szDestWarpZ, szLoc, 3);

				DoWarp((float)atof(szDestWarpY), (float)atof(szDestWarpX), (float)atof(szDestWarpZ));
			}
		}
	}
}

VOID waypoint(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar || !pZoneInfo)
		return;
	PZONEINFO Zone = (PZONEINFO)pZoneInfo;
	CHAR WaypointsINI[MAX_STRING] = { 0 };
	CHAR szData[MAX_STRING] = { 0 };
	CHAR szExisting[MAX_STRING] = { 0 };
	CHAR szDesc[MAX_STRING] = { 0 };
	CHAR szName[MAX_STRING] = { 0 };
	CHAR szCommand[MAX_STRING] = { 0 };
	CHAR szBuffer[MAX_STRING] = { 0 };
	CHAR szMsg[MAX_STRING] = { 0 };
	CHAR WaypointList[MAX_STRING * 10] = { 0 };
	PCHAR pWaypointList = WaypointList;
	CHAR szKey[MAX_STRING] = { 0 };
	CHAR szValue[MAX_STRING] = { 0 };

	sprintf_s(WaypointsINI, "%s\\waypoints.ini", gPathMQRoot);
	GetArg(szCommand, szLine, 1);

	if (szCommand[0] == 0 || !_stricmp(szCommand, "help")) {
		WriteChatColor("Usage: /wp add <name> <description>", CONCOLOR_RED);
		WriteChatColor("       /wp del <name>", CONCOLOR_RED);
		WriteChatColor("       /wp list", CONCOLOR_RED);
		return;
	}

	if (!_stricmp(szCommand, "add")) {
		GetArg(szName, szLine, 2);
		GetArg(szDesc, szLine, 3);

		if (szName[0] == 0) {
			WriteChatColor("Usage: /wp add <name> <description>", CONCOLOR_RED);
			return;
		}

		if (szDesc[0] == 0) {
			WriteChatColor("You MUST provide a description for the waypoint", CONCOLOR_RED);
			return;
		}

		GetPrivateProfileString(Zone->ShortName, szName, "", szExisting, MAX_STRING, WaypointsINI);
		if (szExisting[0] != 0) {
			sprintf_s(szMsg, "Waypoint '%s' already exists.", szName);
			WriteChatColor(szMsg, COLOR_LIGHTGREY);
			return;
		}

		sprintf_s(szData, "%3.6f %3.6f %3.6f:%s", pChar->Y, pChar->X, pChar->Z, szDesc);
		WritePrivateProfileString(Zone->ShortName, szName, szData, WaypointsINI);

		sprintf_s(szMsg, "Waypoint \'%s\' added to %s.", szName, WaypointsINI);
		WriteChatColor(szMsg, COLOR_LIGHTGREY);
	}
	else if (!_stricmp(szCommand, "del")) {
		GetArg(szName, szLine, 2);

		if (szName[0] == 0) {
			WriteChatColor("Usage: /wp del <name>", CONCOLOR_RED);
			return;
		}

		WritePrivateProfileString(Zone->ShortName, szName, NULL, WaypointsINI);

		sprintf_s(szMsg, "Waypoint \'%s\' deleted.", szName);
		WriteChatColor(szMsg, COLOR_LIGHTGREY);
	}
	else if (!_stricmp(szCommand, "list")) {
		WriteChatColor("Waypoints List:");
		GetPrivateProfileSection(Zone->ShortName, WaypointList, MAX_STRING * 10, WaypointsINI);

		while (*pWaypointList) {
			const char* equals = strchr(pWaypointList, '=');
			if (equals) {
				const std::string name(pWaypointList, equals - pWaypointList);
				const char* value = equals + 1;
				const char* description = strchr(value, ':');
				if (description && description[1] != 0)
					sprintf_s(szMsg, "%s - %s", name.c_str(), description + 1);
				else
					sprintf_s(szMsg, "%s = %s", name.c_str(), value);
				WriteChatColor(szMsg, COLOR_LIGHTGREY);
			}
			pWaypointList += strlen(pWaypointList) + 1;
		}
	}
	else {
		WriteChatColor("Usage: /wp add <name> <description>", CONCOLOR_RED);
		WriteChatColor("       /wp del <name>", CONCOLOR_RED);
		WriteChatColor("       /wp list", CONCOLOR_RED);
	}
}

bool WriteFloatToMemory(DWORD_PTR address, float value)
{
	if (GetGameState() != GAMESTATE_INGAME)
		return false;

	DWORD oldProtect = 0;
	if (!VirtualProtect(reinterpret_cast<LPVOID>(address), sizeof(float), PAGE_EXECUTE_READWRITE, &oldProtect))
		return false;

	*reinterpret_cast<float*>(address) = value;
	return VirtualProtect(reinterpret_cast<LPVOID>(address), sizeof(float), oldProtect, &oldProtect) != FALSE;
}
static bool IsValidSafeLocation(const SafeLocation& location)
{
	return std::isfinite(location.y) && std::isfinite(location.x) && std::isfinite(location.z);
}

static bool IsZeroSafeLocation(const SafeLocation& location)
{
	return location.y == 0.0f && location.x == 0.0f && location.z == 0.0f;
}

bool LoadRecordedSafeLocation(PZONEINFO zone, SafeLocation& location)
{
	if (!zone || zone->ShortName[0] == 0 || INIFileName[0] == 0)
		return false;

	const std::string value = GetPrivateProfileString(
		kSafeLocationsSection, zone->ShortName, "", INIFileName);
	if (value.empty() || sscanf_s(value.c_str(), "%f %f %f", &location.y, &location.x, &location.z) != 3)
		return false;

	return IsValidSafeLocation(location);
}

static bool EnsureSafeLocationConfigDirectory()
{
	if (INIFileName[0] == 0)
		return false;

	std::filesystem::path iniPath(INIFileName);
	const std::filesystem::path parentPath = iniPath.parent_path();
	if (parentPath.empty())
		return true;

	std::error_code error;
	std::filesystem::create_directories(parentPath, error);
	return !error && std::filesystem::is_directory(parentPath, error);
}

static bool SaveSafeLocation(PZONEINFO zone, const SafeLocation& current, bool overwrite)
{
	gLastSafeLocationSaveError = ERROR_SUCCESS;
	if (!zone || zone->ShortName[0] == 0 || INIFileName[0] == 0)
	{
		gLastSafeLocationSaveError = ERROR_PATH_NOT_FOUND;
		return false;
	}
	if (!IsValidSafeLocation(current))
	{
		gLastSafeLocationSaveError = ERROR_INVALID_DATA;
		return false;
	}

	SafeLocation existing;
	if (!overwrite && LoadRecordedSafeLocation(zone, existing))
		return true;

	if (!EnsureSafeLocationConfigDirectory())
	{
		gLastSafeLocationSaveError = ERROR_PATH_NOT_FOUND;
		return false;
	}

	char value[MAX_STRING] = { 0 };
	sprintf_s(value, "%3.6f %3.6f %3.6f", current.y, current.x, current.z);
	SetLastError(ERROR_SUCCESS);
	const bool saved = WritePrivateProfileString(kSafeLocationsSection, zone->ShortName, value, INIFileName) != FALSE;
	if (!saved)
		gLastSafeLocationSaveError = GetLastError();
	return saved;
}

bool SaveRecordedSafeLocation(PZONEINFO zone, bool overwrite)
{
	return SaveSafeLocation(zone,
		SafeLocation{ zone ? zone->SafeYLoc : 0.0f, zone ? zone->SafeXLoc : 0.0f, zone ? zone->SafeZLoc : 0.0f },
		overwrite);
}

bool RecordCurrentZoneSafeLocation(bool announce)
{
	PZONEINFO zone = (PZONEINFO)pZoneInfo;
	if (!zone || zone->ShortName[0] == 0)
		return false;

	SafeLocation existing;
	const bool alreadyRecorded = LoadRecordedSafeLocation(zone, existing);
	if (!SaveRecordedSafeLocation(zone, false))
		return false;

	if (announce && !alreadyRecorded)
	{
		char message[MAX_STRING] = { 0 };
		sprintf_s(message, "[MQ2RWarp] Recorded %s safe location: Y:%3.2f X:%3.2f Z:%3.2f.",
			zone->ShortName, zone->SafeYLoc, zone->SafeXLoc, zone->SafeZLoc);
		WriteChatColor(message, COLOR_PURPLE);
	}

	return true;
}

void TrackCurrentZone()
{
	constexpr int kZeroLocationWaitPulses = 30;
	PZONEINFO zone = (PZONEINFO)pZoneInfo;
	if (GetGameState() != GAMESTATE_INGAME || !zone || zone->ShortName[0] == 0)
		return;

	if (_stricmp(gLastRecordedZone, zone->ShortName) != 0)
	{
		strcpy_s(gLastRecordedZone, zone->ShortName);
		gSafeLocationWaitPulses = 0;
	}

	SafeLocation existing;
	if (LoadRecordedSafeLocation(zone, existing))
		return;

	SafeLocation live{ zone->SafeYLoc, zone->SafeXLoc, zone->SafeZLoc };
	++gSafeLocationWaitPulses;

	// Zone data can briefly expose 0,0,0 while the client finishes loading.
	// Wait a few pulses so a real non-zero safe location is not permanently
	// cached as the initial value. After the wait, 0,0,0 remains valid.
	if (IsZeroSafeLocation(live) && gSafeLocationWaitPulses < kZeroLocationWaitPulses)
		return;

	// A failed automatic write is retried at most once per second and never
	// emits chat output. Manual /safeloc record still reports its own failure.
	if ((gSafeLocationWaitPulses - kZeroLocationWaitPulses) % 30 != 0)
		return;

	RecordCurrentZoneSafeLocation(true);
}

VOID SafeLocationCommand(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar || !pZoneInfo)
		return;

	PZONEINFO zone = (PZONEINFO)pZoneInfo;
	CHAR command[MAX_STRING] = { 0 };
	GetArg(command, szLine, 1);

	if (command[0] == 0 || !_stricmp(command, "show"))
	{
		SafeLocation recorded;
		if (LoadRecordedSafeLocation(zone, recorded))
		{
			WriteChatf("[MQ2RWarp] %s recorded safe location: Y:%3.2f X:%3.2f Z:%3.2f.",
				zone->ShortName, recorded.y, recorded.x, recorded.z);
		}
		else
		{
			WriteChatColor("[MQ2RWarp] This zone has no recorded safe location.", CONCOLOR_RED);
		}
		WriteChatf("[MQ2RWarp] Live client safe location: Y:%3.2f X:%3.2f Z:%3.2f.",
			zone->SafeYLoc, zone->SafeXLoc, zone->SafeZLoc);
		return;
	}

	if (!_stricmp(command, "list"))
	{
		const auto keys = GetPrivateProfileKeys<MAX_STRING>(kSafeLocationsSection, INIFileName);
		if (keys.empty())
		{
			WriteChatColor("[MQ2RWarp] No safe locations have been recorded.", CONCOLOR_RED);
			return;
		}

		WriteChatColor("[MQ2RWarp] Recorded safe locations:", COLOR_PURPLE);
		for (const std::string& key : keys)
		{
			const std::string value = GetPrivateProfileString(
				kSafeLocationsSection, key, "", INIFileName);
			if (!value.empty())
				WriteChatf("  %s: %s", key.c_str(), value.c_str());
		}
		return;
	}
	if (!_stricmp(command, "record") || !_stricmp(command, "save") || !_stricmp(command, "refresh"))
	{
		const bool overwrite = !_stricmp(command, "refresh");
		if (SaveRecordedSafeLocation(zone, overwrite))
			WriteChatf("[MQ2RWarp] %s safe location %s: Y:%3.2f X:%3.2f Z:%3.2f.",
				zone->ShortName, overwrite ? "refreshed" : "recorded", zone->SafeYLoc, zone->SafeXLoc, zone->SafeZLoc);
		else if (gLastSafeLocationSaveError == ERROR_INVALID_DATA)
			WriteChatf("[MQ2RWarp] Zone metadata has invalid safe coordinates (Y:%g X:%g Z:%g); no file write was attempted. Use /safeloc here to record your current position.",
				zone->SafeYLoc, zone->SafeXLoc, zone->SafeZLoc);
		else
			WriteChatf("[MQ2RWarp] Could not save this zone's safe location (error %lu) to %s.",
				gLastSafeLocationSaveError, INIFileName);
		return;
	}

	if (!_stricmp(command, "here"))
	{
		const SafeLocation current{ pChar->Y, pChar->X, pChar->Z };
		if (SaveSafeLocation(zone, current, true))
			WriteChatf("[MQ2RWarp] %s safe location recorded from your current position: Y:%3.2f X:%3.2f Z:%3.2f.",
				zone->ShortName, current.y, current.x, current.z);
		else
			WriteChatf("[MQ2RWarp] Could not save your current position (error %lu) to %s.",
				gLastSafeLocationSaveError, INIFileName);
		return;
	}

	if (!_stricmp(command, "clear"))
	{
		if (INIFileName[0] != 0 &&
			DeletePrivateProfileKey(kSafeLocationsSection, zone->ShortName, INIFileName))
			WriteChatf("[MQ2RWarp] Cleared the recorded safe location for %s.", zone->ShortName);
		else
			WriteChatColor("[MQ2RWarp] Could not clear this zone's safe location.", CONCOLOR_RED);
		return;
	}

	WriteChatColor("Usage: /safeloc [show|record|here|refresh|clear|list]", CONCOLOR_RED);
}
VOID DoWarp(float y, float x, float z)
{
	if (GetGameState() != GAMESTATE_INGAME || !pCharSpawn)
		return;
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0)
	{
		AoBScan();
	}
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0) {
		WriteChatColor("[MQ2RWarp] AoB scan failed (MLPTSC offset = 0); aborting warp.", CONCOLOR_RED);
		return;
	}
	PZONEINFO Zone = (PZONEINFO)pZoneInfo;
	if (!Zone)
	{
		WriteChatColor("[MQ2RWarp] Zone information is unavailable; warp cancelled.", CONCOLOR_RED);
		return;
	}
	float SafeY = Zone->SafeYLoc;
	float SafeX = Zone->SafeXLoc;
	float SafeZ = Zone->SafeZLoc;

	Zone->SafeYLoc = y;
	Zone->SafeXLoc = x;
	Zone->SafeZLoc = z;
	const bool wroteSafeY = WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Y, y);
	const bool wroteSafeX = WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_X, x);
	const bool wroteSafeZ = WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Z, z);
	if (!wroteSafeY || !wroteSafeX || !wroteSafeZ)
	{
		WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Y, SafeY);
		WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_X, SafeX);
		WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Z, SafeZ);
		Zone->SafeYLoc = SafeY;
		Zone->SafeXLoc = SafeX;
		Zone->SafeZLoc = SafeZ;
		WriteChatColor("[MQ2RWarp] Safe-coordinate memory is not writable; warp cancelled.", CONCOLOR_RED);
		return;
	}

	CHAR szMsg[MAX_STRING] = { 0 };
	sprintf_s(szMsg, "Warping to: Y:%3.2f, X:%3.2f, Z:%3.2f.", Zone->SafeYLoc, Zone->SafeXLoc, Zone->SafeZLoc);
	WriteChatColor(szMsg, COLOR_PURPLE);

	DWORD MLPTSC = CDisplay__MoveLocalPlayerToSafeCoords;
	__asm call dword ptr[MLPTSC];

	WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Y, SafeY);
	WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_X, SafeX);
	WriteFloatToMemory(BASE_ADDRESS + ADDRESS_SAFE_Z, SafeZ);
	Zone->SafeYLoc = SafeY;
	Zone->SafeXLoc = SafeX;
	Zone->SafeZLoc = SafeZ;
}

std::string DWORDToHexString(DWORD value, INT maxLength) {
	std::stringstream stream;
	stream << "0x" << std::uppercase << std::setfill('0') << std::setw(maxLength) << std::hex << value;
	return stream.str();
}


bool AoBScan()
{
	if (GetGameState() != GAMESTATE_INGAME)
		return false;

	CDisplay__MoveLocalPlayerToSafeCoords = 0;
	LocalCEverQuest__DoTheZone = 0;
	HMODULE hModule = ::GetModuleHandleW(nullptr);
	if (!hModule)
	{
		WriteChatColor("[MQ2RWarp] Could not locate the EQ module.", CONCOLOR_RED);
		CDisplay__MoveLocalPlayerToSafeCoords = 0;
		return false;
	}

	MODULEINFO modInfo = {};
	if (!GetModuleInformation(GetCurrentProcess(), hModule, &modInfo, sizeof(modInfo)) || modInfo.SizeOfImage == 0)
	{
		WriteChatColor("[MQ2RWarp] Could not read EQ module information.", CONCOLOR_RED);
		CDisplay__MoveLocalPlayerToSafeCoords = 0;
		return false;
	}

	EQGameBaseAddress = reinterpret_cast<uintptr_t>(hModule);
	DWORD_PTR baseAddress = EQGameBaseAddress;
	BASE_ADDRESS = static_cast<DWORD>(baseAddress);
	std::string message3 = "[MQ2RWarp] BaseAddress: " + DWORDToHexString(static_cast<DWORD>(baseAddress), 6);
	WriteChatColor(message3.c_str(), CONCOLOR_RED);

		const uint8_t patternMLPTSC[] = { 0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x58 ,0x64 ,0xD9 ,0xC9 ,0xD9 ,0x58 ,0x68 ,0xD9 ,0x58 ,0x6C ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0x6A ,0x00 ,0x6A ,0x00 ,0x6A ,0x03 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0xEE ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x50 ,0x70 ,0xD9 ,0x50 ,0x74 ,0x6A ,0x00 ,0xD9 ,0x50 ,0x78 ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x90 ,0x8C ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x91 ,0x88 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x5A ,0x7C ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xC7 ,0x40 ,0x24 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xC7 ,0x81 ,0xD4 ,0x02 ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0x85 ,0xC0 ,0x74 ,0x40 ,0x8B ,0x50 ,0x08 ,0x8B ,0x4A ,0x04 ,0x8B ,0x54 ,0x01 ,0x08 ,0x8D ,0x4C ,0x01 ,0x08 ,0x8B ,0x42 ,0x58 ,0xFF ,0xD0 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x48 ,0x08 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x51 ,0x04 ,0xD9 ,0x5C ,0x02 ,0x34 ,0x8D ,0x44 ,0x02 ,0x08 ,0xD9 ,0xC9 ,0xD9 ,0x58 ,0x30 ,0xD9 ,0x58 ,0x34 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD8 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x6A ,0x01 ,0x83 ,0xEC ,0x0C ,0xD9 ,0x5C ,0x24 ,0x08 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x5C ,0x24 ,0x04 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x1C ,0x24 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0xFF ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0xC0 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xDA ,0xE9 ,0xDF ,0xE0 ,0xF6 ,0xC4 ,0x44 ,0x7B ,0x0A ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x58 ,0x28 ,0xEB ,0x02 ,0xDD ,0xD8 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0x85 ,0xC9 ,0x0F ,0x84 ,0x00 ,0x00 ,0x00 ,0x00 ,0x3B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0x0F ,0x84 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0x85 ,0xC0 ,0x75 ,0x13 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0x85 ,0xC0 ,0x0F ,0x84 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xA1 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x6A ,0x01 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0x83 ,0xEC ,0x0C ,0xD9 ,0x58 ,0x64 ,0xD9 ,0xC9 ,0xD9 ,0x58 ,0x68 ,0xD9 ,0x58 ,0x6C ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD8 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x5C ,0x24 ,0x08 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x5C ,0x24 ,0x04 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x1C ,0x24 ,0xE8 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0xC0 ,0xD9 ,0x05 ,0x00 ,0x00 ,0x00 ,0x00 ,0xDA ,0xE9 ,0xDF ,0xE0 ,0xF6 ,0xC4 ,0x44 ,0x7B ,0x14 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xD9 ,0x59 ,0x28 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xE9 ,0x00 ,0x00 ,0x00 ,0x00 ,0x8B ,0x00 ,0x00 ,0x00 ,0x00 ,0x00 ,0xDD ,0xD8 ,0xE9 ,0x00 ,0x00 ,0x00 ,0x00 ,0xC3 };
		char* maskMLPTSC = "xx????x????xx????xx????xxxxxxxxxxxx?????x????x?????xxxxxxx????xxx????xxxxxxxxxxxx????xxxxxxx?????xxxxxxx?????xxxx????xxxxxxxx?????x????x?????xxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxxxxxx????x????xx????xxxxx????xxxxxxxxxxxxxxxxxxxxx????x?????xx????xxxxxxxxxxx????xxxxxx????xxxx????xx????xxxx????xxxxxxxxxx????xxxxxxxx?????x????x?????xxxx????x?????xx????x????xxxxx?????x????xxxx????xx????x????xx????xxxx????xxxxxxxxxxxxxxx?????xx????xx????xxxxxx????xxxxxx????xxxx????xxxx????xxxxxxxxxx?????xxxx?????x????x?????xxx????x";
		const uint8_t patternDoTheZone[] = { 0xA1, 0x00, 0x00, 0x00, 0x00, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0x81, 0xEC, 0x1C, 0x08, 0x00, 0x00, 0x53, 0x8B, 0x9C, 0x24, 0x24, 0x08, 0x00, 0x00, 0x84, 0xDB, 0x74, 0x4D, 0x80, 0xB9, 0x80, 0x2D, 0x00, 0x00, 0x00, 0x74, 0x3A, 0x8D, 0x44, 0x24, 0x04, 0x50, 0xC7, 0x44, 0x24, 0x08, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x11, 0x8B, 0x92, 0xD0, 0x00, 0x00, 0x00, 0x6A, 0x01, 0x8D, 0x44, 0x24, 0x08, 0x50, 0xFF, 0xD2, 0x8B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x01, 0x8B, 0x90, 0xD4, 0x00, 0x00, 0x00, 0x53, 0xFF, 0xD2, 0x5B, 0x81, 0xC4, 0x1C, 0x08, 0x00, 0x00, 0xC2, 0x04, 0x00 };
		const char* maskDoTheZone = "x????xx????xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx????x?????xxxxxxxxxxxxxxxxxx?????xxxxxxxxxxxxxxxxxxxxx";

	CDisplay__MoveLocalPlayerToSafeCoords = FindPattern(EQGameBaseAddress, modInfo.SizeOfImage, patternMLPTSC, maskMLPTSC);
	LocalCEverQuest__DoTheZone = FindPattern(EQGameBaseAddress, modInfo.SizeOfImage, patternDoTheZone, maskDoTheZone);

	WriteChatf("[MQ2RWarp] CDisplay__MoveLocalPlayerToSafeCoords: 0x%p", (void*)CDisplay__MoveLocalPlayerToSafeCoords);
	WriteChatf("[MQ2RWarp] LocalCEverQuest__DoTheZone: 0x%p", (void*)LocalCEverQuest__DoTheZone);
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0)
		return false;

	// The pattern starts with FLD [SafeX], MOV EAX, [pCharSpawn],
	// FLD [SafeZ], FLD [SafeY]. Convert those absolute references to RVAs.
	const DWORD absSafeX = *reinterpret_cast<DWORD*>(CDisplay__MoveLocalPlayerToSafeCoords + 2);
	const DWORD absSafeZ = *reinterpret_cast<DWORD*>(CDisplay__MoveLocalPlayerToSafeCoords + 13);
	const DWORD absSafeY = *reinterpret_cast<DWORD*>(CDisplay__MoveLocalPlayerToSafeCoords + 19);
	const uintptr_t imageEnd = baseAddress + modInfo.SizeOfImage;
	const auto validGlobal = [baseAddress, imageEnd](DWORD address) {
		return static_cast<uintptr_t>(address) >= baseAddress &&
			static_cast<uintptr_t>(address) + sizeof(float) <= imageEnd;
	};
	if (!validGlobal(absSafeX) || !validGlobal(absSafeY) || !validGlobal(absSafeZ))
	{
		WriteChatColor("[MQ2RWarp] Safe-coordinate references are outside the EQ image.", CONCOLOR_RED);
		CDisplay__MoveLocalPlayerToSafeCoords = 0;
		return false;
	}

	ADDRESS_SAFE_Y = absSafeY - static_cast<DWORD>(baseAddress);
	ADDRESS_SAFE_X = absSafeX - static_cast<DWORD>(baseAddress);
	ADDRESS_SAFE_Z = absSafeZ - static_cast<DWORD>(baseAddress);
	WriteChatf("[MQ2RWarp] SafeY: 0x%p (rva 0x%X)", (void*)absSafeY, ADDRESS_SAFE_Y);
	WriteChatf("[MQ2RWarp] SafeX: 0x%p (rva 0x%X)", (void*)absSafeX, ADDRESS_SAFE_X);
	WriteChatf("[MQ2RWarp] SafeZ: 0x%p (rva 0x%X)", (void*)absSafeZ, ADDRESS_SAFE_Z);
	return true;
}
VOID ShowOffsets()
{
	std::string message1 = "[MQ2RWarp]CDisplay__MoveLocalPlayerToSafeCoords: " + DWORDToHexString(CDisplay__MoveLocalPlayerToSafeCoords, 6);
	WriteChatColor(message1.c_str(), CONCOLOR_RED);
	std::string message2 = "[MQ2RWarp]LocalCEverQuest__DoTheZone: " + DWORDToHexString(LocalCEverQuest__DoTheZone, 6);
	WriteChatColor(message2.c_str(), CONCOLOR_RED);
	std::string message4 = "[MQ2RWarp]SafeY rva: " + DWORDToHexString(ADDRESS_SAFE_Y, 6) + "  abs: " + DWORDToHexString(BASE_ADDRESS + ADDRESS_SAFE_Y, 6);
	WriteChatColor(message4.c_str(), CONCOLOR_RED);
	std::string message5 = "[MQ2RWarp]SafeX rva: " + DWORDToHexString(ADDRESS_SAFE_X, 6) + "  abs: " + DWORDToHexString(BASE_ADDRESS + ADDRESS_SAFE_X, 6);
	WriteChatColor(message5.c_str(), CONCOLOR_RED);
	std::string message6 = "[MQ2RWarp]SafeZ rva: " + DWORDToHexString(ADDRESS_SAFE_Z, 6) + "  abs: " + DWORDToHexString(BASE_ADDRESS + ADDRESS_SAFE_Z, 6);
	WriteChatColor(message6.c_str(), CONCOLOR_RED);
}

VOID DoShowOffsets(PSPAWNINFO pChar, PCHAR szLine)
{
	ShowOffsets();
}

VOID DoAoBScan(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME)
		return;
	WriteChatColor("[MQ2RWarp]Starting AoB scan...", CONCOLOR_GREEN);
	WriteChatColor(AoBScan() ? "[MQ2RWarp] AoB scan completed." : "[MQ2RWarp] AoB scan failed.", CONCOLOR_GREEN);
}

VOID GateBind(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pCharSpawn)
		return;
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0)
	{
		AoBScan();
	}
	if (CDisplay__MoveLocalPlayerToSafeCoords == 0x0) {
		WriteChatColor("[MQ2RWarp] AoB scan failed; can't gate.", CONCOLOR_RED);
		return;
	}
	WriteChatColor("Gating...", CONCOLOR_RED);
	//pChar->Type = SPAWN_CORPSE;
	DWORD MLPTSC = CDisplay__MoveLocalPlayerToSafeCoords;
	__asm call dword ptr[MLPTSC];
}

VOID ZoneShift(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar)
		return;
	CHAR szMsg[MAX_STRING] = { 0 };
	int ZoneToGoTo = GetZoneID(szLine);

	if (ZoneToGoTo == -1) {
		WriteChatColor("Wrong Zone.ShortName, aborting!!", CONCOLOR_RED);
		return;
	}

	sprintf_s(szMsg, "Going to zone %s, id %d", szLine, ZoneToGoTo);
	WriteChatColor(szMsg, USERCOLOR_DEFAULT);

	PcProfile* pChar2 = GetPcProfile();
	if (!pChar2)
	{
		WriteChatColor("Could not access the player profile; aborting.", CONCOLOR_RED);
		return;
	}
	pChar2->BoundLocations[0].ZoneBoundID = ZoneToGoTo;
	pChar->Type = SPAWN_CORPSE;
}

VOID doFade(PSPAWNINFO pChar, PCHAR szLine)
{
	if (GetGameState() != GAMESTATE_INGAME || !pChar)
		return;
	PZONEINFO Zone = (PZONEINFO)pZoneInfo;
	if (!Zone)
		return;
	int nZoneID = GetZoneID(Zone->ShortName);

	PcProfile* pChar2 = GetPcProfile();
	if (!pChar2 || nZoneID == -1)
		return;
	pChar2->BoundLocations[0].ZoneBoundID = nZoneID;
	pChar2->BoundLocations[0].ZoneBoundY = 0;
	pChar2->BoundLocations[0].ZoneBoundX = 0;
	pChar2->BoundLocations[0].ZoneBoundZ = 0;

	WriteChatColor("Fading Memories.", COLOR_PURPLE);
	pChar->Type = SPAWN_CORPSE;
}

PLUGIN_API VOID OnPulse()
{
	static bool scanned = false;

	if (GetGameState() == GAMESTATE_INGAME)
	{
		TrackCurrentZone();

		if (!scanned)
		{
			AoBScan();
			scanned = true;  // Only scan once per plugin load/game session
		}
	}
}

PLUGIN_API VOID OnZoned()
{
	gLastRecordedZone[0] = 0;
	TrackCurrentZone();
}


PLUGIN_API VOID InitializePlugin(VOID)
{
	DebugSpewAlways("Initializing MQ2RWarp");
	AoBScan();
	AddCommand("/warp", Warp);
	AddCommand("/zwarp", zWarp);
	AddCommand("/loc", ExactLocation);
	AddCommand("/exactloc", ExactLocation);
	AddCommand("/gate", GateBind);
	AddCommand("/zone", ZoneShift);
	AddCommand("/fade", doFade);
	AddCommand("/aobscan", DoAoBScan);
	AddCommand("/warpoffsets", DoShowOffsets);
	AddCommand("/wp", waypoint);
	AddCommand("/waypoint", waypoint);
	AddCommand("/safeloc", SafeLocationCommand);
}

PLUGIN_API VOID ShutdownPlugin(VOID)
{
	DebugSpewAlways("Shutting down MQ2RWarp");

	RemoveCommand("/warp");
	RemoveCommand("/zwarp");
	RemoveCommand("/loc");
	RemoveCommand("/exactloc");
	RemoveCommand("/gate");
	RemoveCommand("/zone");
	RemoveCommand("/fade");
	RemoveCommand("/aobscan");
	RemoveCommand("/warpoffsets");
	RemoveCommand("/wp");
	RemoveCommand("/waypoint");
	RemoveCommand("/safeloc");
}