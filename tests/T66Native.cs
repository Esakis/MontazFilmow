using System;
using System.Runtime.InteropServices;
using System.Drawing;
using System.Drawing.Imaging;
using System.Collections.Generic;
using System.Text;

public static class T66Native {
    public static bool ContainsSequence(byte[] haystack,byte[] needle) {
        if(needle.Length==0) return false;
        int[] prefix=new int[needle.Length];
        for(int i=1,j=0;i<needle.Length;i++) { while(j>0 && needle[i]!=needle[j]) j=prefix[j-1]; if(needle[i]==needle[j]) j++; prefix[i]=j; }
        for(int i=0,j=0;i<haystack.Length;i++) { while(j>0 && haystack[i]!=needle[j]) j=prefix[j-1]; if(haystack[i]==needle[j]) j++; if(j==needle.Length) return true; }
        return false;
    }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowsProc callback, IntPtr param);
    delegate bool EnumWindowsProc(IntPtr h, IntPtr param);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder name,int n);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h,StringBuilder title,int n);
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr h,int id);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr h);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr h,EnumWindowsProc callback,IntPtr p);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out RECT r);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h,out RECT r);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr h,uint msg,IntPtr w,string l,uint flags,uint timeout,out IntPtr result);
    [DllImport("user32.dll",SetLastError=true)] static extern bool PostMessage(IntPtr h,uint msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h,IntPtr dc,uint flags);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int Left,Top,Right,Bottom; }
    public static IntPtr Dialog(uint pid) {
        IntPtr found=IntPtr.Zero;
        EnumWindows((h,p)=> { uint owner; GetWindowThreadProcessId(h,out owner); if(owner!=pid || !IsWindowVisible(h)) return true;
            var s=new StringBuilder(100); GetClassName(h,s,s.Capacity); if(s.ToString()=="#32770") {found=h; return false;} return true; },IntPtr.Zero);
        return found;
    }
    public static IntPtr DialogWithTitle(uint pid,string expected) {
        IntPtr found=IntPtr.Zero;
        EnumWindows((h,p)=> { uint owner; GetWindowThreadProcessId(h,out owner); if(owner!=pid || !IsWindowVisible(h)) return true;
            var cls=new StringBuilder(100); var title=new StringBuilder(512); GetClassName(h,cls,cls.Capacity); GetWindowText(h,title,title.Capacity);
            if(cls.ToString()=="#32770" && title.ToString().StartsWith(expected,StringComparison.Ordinal)) {found=h; return false;} return true; },IntPtr.Zero);
        return found;
    }
    public static bool SetDialogPath(IntPtr dialog,uint pid,string path) {
        uint owner; GetWindowThreadProcessId(dialog,out owner); if(owner!=pid || !IsWindowVisible(dialog)) return false;
        IntPtr edit=IntPtr.Zero; int lowest=int.MinValue;
        EnumChildWindows(dialog,(h,p)=> { if(!IsWindowVisible(h)) return true; var s=new StringBuilder(100); GetClassName(h,s,s.Capacity); RECT r;
            if(s.ToString()=="Edit" && GetWindowRect(h,out r) && r.Bottom>lowest){ lowest=r.Bottom; edit=h; } return true; },IntPtr.Zero);
        if(edit==IntPtr.Zero) return false; IntPtr result;
        if(SendMessageTimeout(edit,0x000c,IntPtr.Zero,path,0x0002,2000,out result)==IntPtr.Zero || result==IntPtr.Zero) return false;
        IntPtr ok=GetDlgItem(dialog,1); return ok!=IntPtr.Zero && PostMessage(ok,0x00f5,IntPtr.Zero,IntPtr.Zero);
    }
    public static string DescribeDialog(IntPtr dialog,uint pid) {
        uint owner; GetWindowThreadProcessId(dialog,out owner); if(owner!=pid) return "wrong pid";
        var s=new StringBuilder(); EnumChildWindows(dialog,(h,p)=> {var cls=new StringBuilder(100);GetClassName(h,cls,cls.Capacity);RECT r;GetWindowRect(h,out r);
            s.AppendFormat("class={0} visible={1} id={2} y={3}\n",cls,IsWindowVisible(h),GetDlgCtrlID(h),r.Bottom);return true;},IntPtr.Zero); return s.ToString();
    }
    public static bool Capture(IntPtr h,uint pid,string path) {
        uint owner; GetWindowThreadProcessId(h,out owner); RECT r;
        if(owner!=pid || !IsWindowVisible(h) || !GetWindowRect(h,out r) || r.Right<=r.Left || r.Bottom<=r.Top) return false;
        using(var image=new Bitmap(r.Right-r.Left,r.Bottom-r.Top,PixelFormat.Format32bppArgb)) using(var g=Graphics.FromImage(image)) {
            IntPtr dc=g.GetHdc(); bool ok=PrintWindow(h,dc,2); g.ReleaseHdc(dc); if(!ok) return false; image.Save(path,ImageFormat.Png); return true;
        }
    }
    public static bool Focus(IntPtr h,uint pid) { uint owner; GetWindowThreadProcessId(h,out owner); return owner==pid && SetForegroundWindow(h); }
    public static bool Click(IntPtr h,uint pid,int x,int y) {
        uint owner; GetWindowThreadProcessId(h,out owner); RECT r;
        if(owner!=pid || !IsWindowVisible(h) || !GetClientRect(h,out r) || x<0 || y<0 || x>=r.Right || y>=r.Bottom) return false;
        IntPtr pos=(IntPtr)((y<<16)|(x&0xffff));
        if(!PostMessage(h,0x0200,IntPtr.Zero,pos)) return false;
        System.Threading.Thread.Sleep(120);
        if(!PostMessage(h,0x0201,(IntPtr)1,pos)) return false;
        System.Threading.Thread.Sleep(120);
        return PostMessage(h,0x0202,IntPtr.Zero,pos);
    }
    public static int ClientWidth(IntPtr h,uint pid) { uint owner; GetWindowThreadProcessId(h,out owner); RECT r; return owner==pid && GetClientRect(h,out r) ? r.Right : 0; }
    public static bool Space(IntPtr h,uint pid) { uint owner; GetWindowThreadProcessId(h,out owner); return owner==pid && PostMessage(h,0x0100,(IntPtr)0x20,IntPtr.Zero) && PostMessage(h,0x0101,(IntPtr)0x20,IntPtr.Zero); }
    public static bool Key(IntPtr h,uint pid,int key) { uint owner; GetWindowThreadProcessId(h,out owner); return owner==pid && PostMessage(h,0x0100,(IntPtr)key,IntPtr.Zero) && PostMessage(h,0x0101,(IntPtr)key,IntPtr.Zero); }
    public static bool Close(IntPtr h,uint pid) { uint owner; GetWindowThreadProcessId(h,out owner); return owner==pid && IsWindowVisible(h) && PostMessage(h,0x0010,IntPtr.Zero,IntPtr.Zero); }
    public static string DescribeWindow(IntPtr h,uint pid) { uint owner; GetWindowThreadProcessId(h,out owner); return String.Format("pid_match={0} visible={1} enabled={2} hwnd_nonzero={3}",owner==pid,IsWindowVisible(h),IsWindowEnabled(h),h!=IntPtr.Zero); }
    public static string DescribeOwnedWindows(uint pid) {
        var result=new StringBuilder(); EnumWindows((h,p)=> { uint owner; GetWindowThreadProcessId(h,out owner); if(owner!=pid) return true;
            var cls=new StringBuilder(100); GetClassName(h,cls,cls.Capacity); result.AppendFormat("class={0} visible={1} enabled={2}\n",cls,IsWindowVisible(h),IsWindowEnabled(h)); return true; },IntPtr.Zero); return result.ToString();
    }
    public static int LastError() { return Marshal.GetLastWin32Error(); }
    public static float Peak(uint pid) {
        object enumeratorObj=new MMDeviceEnumerator(); var enumerator=(IMMDeviceEnumerator)enumeratorObj; IMMDevice device;
        Marshal.ThrowExceptionForHR(enumerator.GetDefaultAudioEndpoint(0,1,out device));
        Guid iid=typeof(IAudioSessionManager2).GUID; object managerObj;
        Marshal.ThrowExceptionForHR(device.Activate(ref iid,23,IntPtr.Zero,out managerObj));
        var manager=(IAudioSessionManager2)managerObj; IAudioSessionEnumerator sessions;
        Marshal.ThrowExceptionForHR(manager.GetSessionEnumerator(out sessions)); int count; Marshal.ThrowExceptionForHR(sessions.GetCount(out count));
        float peak=0;
        for(int i=0;i<count;++i) {
            IAudioSessionControl control; Marshal.ThrowExceptionForHR(sessions.GetSession(i,out control));
            var control2=control as IAudioSessionControl2; var meter=control as IAudioMeterInformation;
            if(control2!=null && meter!=null) { uint sessionPid; if(control2.GetProcessId(out sessionPid)>=0 && sessionPid==pid) { float value; if(meter.GetPeakValue(out value)>=0) peak=Math.Max(peak,value); } }
            Marshal.ReleaseComObject(control);
        }
        Marshal.ReleaseComObject(sessions); Marshal.ReleaseComObject(managerObj); Marshal.ReleaseComObject(device); Marshal.ReleaseComObject(enumeratorObj); return peak;
    }
    [ComImport,Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumerator {}
    [ComImport,Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IMMDeviceEnumerator {
        [PreserveSig] int EnumAudioEndpoints(int flow,int mask,out IntPtr devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int flow,int role,out IMMDevice device);
        [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id,out IMMDevice device);
        [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr callback);
        [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr callback);
    }
    [ComImport,Guid("D666063F-1587-4E43-81F1-B948E807363F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IMMDevice {
        [PreserveSig] int Activate(ref Guid iid,int clsctx,IntPtr parameters,[MarshalAs(UnmanagedType.IUnknown)] out object value);
        [PreserveSig] int OpenPropertyStore(int mode,out IntPtr properties); [PreserveSig] int GetId(out IntPtr id); [PreserveSig] int GetState(out int state);
    }
    [ComImport,Guid("77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IAudioSessionManager2 {
        [PreserveSig] int GetAudioSessionControl(IntPtr guid,uint flags,out IntPtr control);
        [PreserveSig] int GetSimpleAudioVolume(IntPtr guid,uint flags,out IntPtr volume);
        [PreserveSig] int GetSessionEnumerator(out IAudioSessionEnumerator enumerator);
        [PreserveSig] int RegisterSessionNotification(IntPtr notification); [PreserveSig] int UnregisterSessionNotification(IntPtr notification);
        [PreserveSig] int RegisterDuckNotification(IntPtr session,IntPtr notification); [PreserveSig] int UnregisterDuckNotification(IntPtr notification);
    }
    [ComImport,Guid("E2F5BB11-0570-40CA-ACDD-3AA01277DEE8"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IAudioSessionEnumerator {
        [PreserveSig] int GetCount(out int count); [PreserveSig] int GetSession(int index,out IAudioSessionControl session);
    }
    [ComImport,Guid("F4B1A599-7266-4319-A8CA-E70ACB11E8CD"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IAudioSessionControl {}
    [ComImport,Guid("BFB7FF88-7239-4FC9-8FA2-07C950BE9C6D"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IAudioSessionControl2 {
        [PreserveSig] int GetState(out int state); [PreserveSig] int GetDisplayName(out IntPtr name); [PreserveSig] int SetDisplayName(IntPtr name,IntPtr context);
        [PreserveSig] int GetIconPath(out IntPtr path); [PreserveSig] int SetIconPath(IntPtr path,IntPtr context); [PreserveSig] int GetGroupingParam(out Guid group);
        [PreserveSig] int SetGroupingParam(ref Guid group,IntPtr context); [PreserveSig] int RegisterAudioSessionNotification(IntPtr notification); [PreserveSig] int UnregisterAudioSessionNotification(IntPtr notification);
        [PreserveSig] int GetSessionIdentifier(out IntPtr id); [PreserveSig] int GetSessionInstanceIdentifier(out IntPtr id); [PreserveSig] int GetProcessId(out uint pid);
        [PreserveSig] int IsSystemSoundsSession(); [PreserveSig] int SetDuckingPreference(bool optOut);
    }
    [ComImport,Guid("C02216F6-8C67-4B5B-9D00-D008E73E0064"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IAudioMeterInformation {
        [PreserveSig] int GetPeakValue(out float peak); [PreserveSig] int GetMeteringChannelCount(out uint count); [PreserveSig] int GetChannelsPeakValues(uint count,IntPtr values); [PreserveSig] int QueryHardwareSupport(out uint mask);
    }
}
