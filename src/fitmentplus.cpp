// FH4 Fitment+ (fitmentplus.dll): wheel spacers (track width front+rear,
// 0.5cm steps to 15cm) + extended ride height with bump-stop fix.
// Moved out of platform.cpp in 4.6.0; SQL identical to proven 4.5.0 form:
// individual statements, no transaction, no recursive CTE (both no-op /
// broke spacers in game), cross-join insert per side (per-level NOT EXISTS
// was quadratic, long load).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "fh4_log.h"
#include "fh4_platform_api.h"
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    fh4log::init_start("fitmentplus", mods_dir);
    FH4PlatformRegister("FH4 Fitment+", "1.0.0");
    // 5.1.4: queue SQL once per PROCESS. F9 hot reload re-inits this
    // DLL in the same session, where the in-memory DB already has
    // MaxRideHeight*1.6 / BumpstopStiffness*0.25 applied; queueing
    // again would compound them. A static alone does not survive
    // FreeLibrary+LoadLibrary, so the guard is a process environment
    // marker (fresh process = fresh DB = queue again).
    static bool queued_once = false;
    char marker[8] = {};
    if (queued_once ||
        GetEnvironmentVariableA("FH4_FITMENTPLUS_SQL_QUEUED", marker, sizeof(marker)) > 0) {
        fh4log::line("FH4 Fitment+ SQL already queued this process, skipped "
                     "(hot reload must not compound ride-height factors)\n");
        FH4_STAGE("fitmentplus-sql-skipped idle");
        fh4log::init_end();
        return;
    }
    queued_once = true;
    SetEnvironmentVariableA("FH4_FITMENTPLUS_SQL_QUEUED", "1");
    int queued = 0;
    auto q = [&](const char* sql) { FH4PlatformAddSql(sql); queued++; };
    FH4_STAGE("queue-wheel-spacers-sql");
    q("DELETE FROM Upgrades WHERE TypeId IN ('59','60') AND Level BETWEEN 1 AND 30 AND id<5900");
    const char* tables[2] = {"List_UpgradeCarBodyTrackSpacingFront", "List_UpgradeCarBodyTrackSpacingRear"};
    const char* sides[2] = {"Front", "Rear"};
    for (int side = 0; side < 2; side++) { char sql[2048];
        for (int l = 1; l <= 30; l++) {
            _snprintf(sql, sizeof(sql),
                "INSERT OR REPLACE INTO Upgrades (id,TypeId,IsException,Name,Level,SortOrder,Description,IconPath,ImagePath) "
                "VALUES (%d,'%d',0,'Wheel spacer %.1f cm',%d,%d,'%s wheel spacer, %.1f cm per side',"
                "'GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\Tire_Rims\\track_width_3.swatchbin',"
                "'GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\Tire_Rims\\track_width_LG_3.swatchbin')",
                (side ? 6000 : 5900) + l, side ? 60 : 59, l * 0.5, l, l, sides[side], l * 0.5);
            q(sql);
        }
        _snprintf(sql, sizeof(sql), "DELETE FROM %s WHERE IsStock=0 AND Level BETWEEN 1 AND 30", tables[side]);
        q(sql);
        // 5.1.8 spacer persistence: the old IDs (800M/850M +
        // CarBodyId*40 + level, up to ~989M) fitted and bought fine
        // in-session but both fitted and owned spacers were lost on
        // restart, while vanilla List_Upgrade Ids max at 16,620,016.
        // Inference: save/load rejects the huge PartId. New IDs are
        // small arithmetic encodings, same proven INSERT form (no
        // rank subquery / CTE: complex statements no-op in game
        // exec, and a correlated rank cost 3.2s/side offline):
        //   front 6000000 + ((CarBodyId/1000)*10 + CarBodyId%1000)*40 + level
        //   rear  8000000 + ((CarBodyId/1000)*10 + CarBodyId%1000)*40 + level
        // Offline proof (decrypted gamedb): 1091 stock bodies, same
        // set front/rear, CarBodyId%1000 in {0,1,2} so the encoding
        // is injective; 32730 distinct IDs per side, front
        // 6,098,801..7,388,430, rear 8,098,801..9,388,430, and zero
        // vanilla Ids in any List_Upgrade table between 6.0M and
        // 10.0M. Old fitted/owned IDs are remapped by the platform
        // exec detour once the profile DB is attached (5.1.8).
        std::string s = "INSERT INTO "; s += tables[side];
        s += " (Id,CarBodyId,Spacing,IsStock,Level,Price) SELECT ";
        s += side ? "8000000" : "6000000";
        s += "+((s.CarBodyId/1000)*10+(s.CarBodyId%1000))*40+v.l,s.CarBodyId,v.l*0.005,0,v.l,v.l*50 FROM (SELECT DISTINCT CarBodyId FROM ";
        s += tables[side]; s += " WHERE IsStock=1) s CROSS JOIN (";
        for (int l = 1; l <= 30; l++) { if (l > 1) s += " UNION ALL "; char b[32]; _snprintf(b, sizeof(b), "SELECT %d AS l", l); s += b; }
        s += ") v";
        q(s.c_str());
    }
    FH4_STAGE("queue-ride-height-sql");
    // Guarded FH6-style ride height (proven 4.3.9/4.5.0): min MAX(0.03,
    // Def*0.35), max *1.6, FH6 bump-stop form, tunable valid rows only.
    // In-memory DB is fresh each launch; once-per-process guard above
    // stops F9 hot reload compounding *1.6/*0.25 in one session.
    q("UPDATE List_SpringDamperPhysics SET MinRideHeight=MAX(0.03,DefRideHeight*0.35) WHERE DefRideHeight>0.05 "
      "AND MinRideHeight<MaxRideHeight AND MaxRideHeight>0.05 "
      "AND SpringDamperPhysicsID IN (SELECT FrontSpringDamperPhysicsID FROM List_UpgradeSpringDamper "
      "UNION SELECT RearSpringDamperPhysicsID FROM List_UpgradeSpringDamper)");
    q("UPDATE List_SpringDamperPhysics SET MaxRideHeight=MaxRideHeight*1.6 "
      "WHERE DefRideHeight>0.05 AND MinRideHeight<MaxRideHeight AND MaxRideHeight>0.05 AND BumpStopHeight>=0");
    q("UPDATE List_SpringDamperPhysics SET MaxCompressHeight=MIN(MaxCompressHeight,0.01), "
      "BumpStopHeight=CASE WHEN BumpStopHeight>0 THEN MIN(BumpStopHeight,0.005) ELSE BumpStopHeight END, "
      "BumpstopStiffness=BumpstopStiffness*0.25 "
      "WHERE DefRideHeight>0.05 AND MinRideHeight<MaxRideHeight AND MaxRideHeight>0.05 AND BumpStopHeight>=0");
    fh4log::line("FH4 Fitment+ 1.0.0: %d SQL statements queued (spacers + ride height)\n", queued);
    FH4_STAGE("fitmentplus-queued idle");
    fh4log::init_end();
}
extern "C" __declspec(dllexport) void FH4ModShutdown() {}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
