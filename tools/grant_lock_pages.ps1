<#
Grants the current Windows user the "Lock pages in memory" right (SeLockMemoryPrivilege), which large (2 MB) pages
need: EU4Perf's heap=mimalloc_large puts the game's heap on them.
Windows 10 Home has no secpol.msc, so the right is added through the LSA API.

  powershell -ExecutionPolicy Bypass -File tools\grant_lock_pages.ps1            # show whether the right is granted
  powershell -ExecutionPolicy Bypass -File tools\grant_lock_pages.ps1 -Grant     # grant it (run as administrator)
  powershell -ExecutionPolicy Bypass -File tools\grant_lock_pages.ps1 -Revoke    # take it back (run as administrator)

A new right takes effect at the next sign-in (sign out and in, or restart).
Run -Grant from a PowerShell started "as administrator" while signed in as the user who plays: the right goes to the
user of the current session, read from the Explorer process owner, so an administrator account elevating this script
still grants it to the player.
#>
param([switch]$Grant, [switch]$Revoke)
$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;

public static class LsaRights {
    [StructLayout(LayoutKind.Sequential)]
    struct LSA_UNICODE_STRING { public ushort Length; public ushort MaximumLength; public IntPtr Buffer; }
    [StructLayout(LayoutKind.Sequential)]
    struct LSA_OBJECT_ATTRIBUTES { public int Length; public IntPtr RootDirectory; public IntPtr ObjectName; public int Attributes; public IntPtr SecurityDescriptor; public IntPtr SecurityQualityOfService; }

    [DllImport("advapi32.dll")] static extern uint LsaOpenPolicy(IntPtr SystemName, ref LSA_OBJECT_ATTRIBUTES ObjectAttributes, int DesiredAccess, out IntPtr PolicyHandle);
    [DllImport("advapi32.dll")] static extern uint LsaAddAccountRights(IntPtr PolicyHandle, byte[] AccountSid, LSA_UNICODE_STRING[] UserRights, int CountOfRights);
    [DllImport("advapi32.dll")] static extern uint LsaRemoveAccountRights(IntPtr PolicyHandle, byte[] AccountSid, bool AllRights, LSA_UNICODE_STRING[] UserRights, int CountOfRights);
    [DllImport("advapi32.dll")] static extern uint LsaEnumerateAccountRights(IntPtr PolicyHandle, byte[] AccountSid, out IntPtr UserRights, out int CountOfRights);
    [DllImport("advapi32.dll")] static extern uint LsaFreeMemory(IntPtr Buffer);
    [DllImport("advapi32.dll")] static extern uint LsaClose(IntPtr ObjectHandle);
    [DllImport("advapi32.dll")] static extern int LsaNtStatusToWinError(uint Status);

    const int POLICY_LOOKUP_NAMES = 0x800, POLICY_CREATE_ACCOUNT = 0x10;
    const uint STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;

    static IntPtr Open(int access) {
        var attrs = new LSA_OBJECT_ATTRIBUTES();
        attrs.Length = Marshal.SizeOf(typeof(LSA_OBJECT_ATTRIBUTES));
        IntPtr h;
        uint s = LsaOpenPolicy(IntPtr.Zero, ref attrs, access, out h);
        if (s != 0) throw new System.ComponentModel.Win32Exception(LsaNtStatusToWinError(s));
        return h;
    }

    static LSA_UNICODE_STRING Str(string v) {
        var u = new LSA_UNICODE_STRING();
        u.Buffer = Marshal.StringToHGlobalUni(v);
        u.Length = (ushort)(v.Length * 2);
        u.MaximumLength = (ushort)(v.Length * 2 + 2);
        return u;
    }

    public static List<string> List(byte[] sid) {
        var result = new List<string>();
        IntPtr h = Open(POLICY_LOOKUP_NAMES);
        try {
            IntPtr rights; int count;
            uint s = LsaEnumerateAccountRights(h, sid, out rights, out count);
            if (s == STATUS_OBJECT_NAME_NOT_FOUND) return result;   // the account has no rights at all
            if (s != 0) throw new System.ComponentModel.Win32Exception(LsaNtStatusToWinError(s));
            int size = Marshal.SizeOf(typeof(LSA_UNICODE_STRING));
            for (int i = 0; i < count; i++) {
                var u = (LSA_UNICODE_STRING)Marshal.PtrToStructure(new IntPtr(rights.ToInt64() + i * size), typeof(LSA_UNICODE_STRING));
                result.Add(Marshal.PtrToStringUni(u.Buffer, u.Length / 2));
            }
            LsaFreeMemory(rights);
        } finally { LsaClose(h); }
        return result;
    }

    public static void Add(byte[] sid, string right) {
        IntPtr h = Open(POLICY_LOOKUP_NAMES | POLICY_CREATE_ACCOUNT);
        var u = Str(right);
        try {
            uint s = LsaAddAccountRights(h, sid, new[] { u }, 1);
            if (s != 0) throw new System.ComponentModel.Win32Exception(LsaNtStatusToWinError(s));
        } finally { Marshal.FreeHGlobal(u.Buffer); LsaClose(h); }
    }

    public static void Remove(byte[] sid, string right) {
        IntPtr h = Open(POLICY_LOOKUP_NAMES | POLICY_CREATE_ACCOUNT);
        var u = Str(right);
        try {
            uint s = LsaRemoveAccountRights(h, sid, false, new[] { u }, 1);
            if (s != 0 && s != STATUS_OBJECT_NAME_NOT_FOUND) throw new System.ComponentModel.Win32Exception(LsaNtStatusToWinError(s));
        } finally { Marshal.FreeHGlobal(u.Buffer); LsaClose(h); }
    }
}
'@

$right = 'SeLockMemoryPrivilege'

# The player: the owner of this session's Explorer, so an elevated prompt of another administrator account still
# targets the user who plays. Falls back to the current identity.
$account = $null
$explorer = Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" |
    Where-Object { $_.SessionId -eq (Get-Process -Id $PID).SessionId } | Select-Object -First 1
if ($explorer) {
    $owner = Invoke-CimMethod -InputObject $explorer -MethodName GetOwner
    if ($owner.ReturnValue -eq 0) { $account = "$($owner.Domain)\$($owner.User)" }
}
if (-not $account) { $account = [Security.Principal.WindowsIdentity]::GetCurrent().Name }
$sid = (New-Object Security.Principal.NTAccount($account)).Translate([Security.Principal.SecurityIdentifier])
$sidBytes = New-Object byte[] $sid.BinaryLength
$sid.GetBinaryForm($sidBytes, 0)

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if ($Grant -or $Revoke) {
    if (-not $isAdmin) { throw 'Run this from PowerShell started as administrator.' }
    if ($Grant) { [LsaRights]::Add($sidBytes, $right); Write-Host "Granted $right to $account. Sign out and in again (or restart) for it to take effect." }
    if ($Revoke) { [LsaRights]::Remove($sidBytes, $right); Write-Host "Revoked $right from $account. Takes effect at the next sign-in." }
}

$granted = $false
try { $granted = ([LsaRights]::List($sidBytes)) -contains $right } catch { Write-Host "Cannot read the account's rights without administrator rights: $($_.Exception.Message)" }
$inToken = [bool](whoami /priv | Select-String -SimpleMatch $right)
Write-Host "$account ($($sid.Value)): $right in policy: $granted; in this session's token: $inToken"
