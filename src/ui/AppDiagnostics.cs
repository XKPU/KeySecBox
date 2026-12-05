// SPDX-FileCopyrightText: 2026 K_PU
// SPDX-License-Identifier: AGPL-3.0-or-later
using System;
using System.IO;

namespace KeySecBox;

/// <summary>
/// 诊断日志：仅在诊断模式下写入 data\trace.log。
/// </summary>
internal static class AppDiagnostics
{
    public static void Trace(string message)
    {
        if (!AppPaths.TraceEnabled) return;
        try { File.AppendAllText(AppPaths.TraceLog, $"[{DateTime.Now:HH:mm:ss.fff}] {message}\n"); } catch { }
    }
}
