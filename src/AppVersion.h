#pragma once

// 应用版本号单一来源：设置页「检测更新」显示与在线更新比较都使用此值。
// 发版清单（online-update spec §8）：发版前更新此处，打 tag 并上传
// zip + anonGameTools-Setup-<ver>.exe + SHA256SUMS.txt + latest.json（含同一版本号）。logo.rc 的 VERSIONINFO（FILEVERSION/PRODUCTVERSION 与两个版本字符串）手写同一版本号，要一起改。
inline const char *const kAppVersion = "1.0.4";
