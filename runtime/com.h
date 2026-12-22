/* Every method of the objects the game uses (Direct3D 8, DirectInput 8, DirectSound 8), in method-table order,
 * and the format of the log of calls that the comparison with the original reads. The numbering: method id = com_first[kind] + index. */
#ifndef R3_COM_H
#define R3_COM_H
enum { COM_D3D, COM_DEVICE, COM_TEXTURE, COM_SURFACE, COM_BUFFER, COM_CUBE, COM_INPUT, COM_INPUTDEVICE, COM_SOUND, COM_SOUNDBUFFER, COM_NOTIFY, COM_KINDS };
typedef struct { const char *name; unsigned char argc; } ComMethod;       /* argc counts the object itself, which is the first argument */
static const ComMethod com_methods[] = {
  /* D3D */
  {"D3D.QueryInterface", 3}, {"D3D.AddRef", 1}, {"D3D.Release", 1}, {"D3D.RegisterSoftwareDevice", 2}, {"D3D.GetAdapterCount", 1},
  {"D3D.GetAdapterIdentifier", 4}, {"D3D.GetAdapterModeCount", 2}, {"D3D.EnumAdapterModes", 4}, {"D3D.GetAdapterDisplayMode", 3}, {"D3D.CheckDeviceType", 6},
  {"D3D.CheckDeviceFormat", 7}, {"D3D.CheckDeviceMultiSampleType", 6}, {"D3D.CheckDepthStencilMatch", 6}, {"D3D.GetDeviceCaps", 4}, {"D3D.GetAdapterMonitor", 2},
  {"D3D.CreateDevice", 7},
  /* Device */
  {"Device.QueryInterface", 3}, {"Device.AddRef", 1}, {"Device.Release", 1}, {"Device.TestCooperativeLevel", 1}, {"Device.GetAvailableTextureMem", 1},
  {"Device.ResourceManagerDiscardBytes", 2}, {"Device.GetDirect3D", 2}, {"Device.GetDeviceCaps", 2}, {"Device.GetDisplayMode", 2}, {"Device.GetCreationParameters", 2},
  {"Device.SetCursorProperties", 4}, {"Device.SetCursorPosition", 4}, {"Device.ShowCursor", 2}, {"Device.CreateAdditionalSwapChain", 3}, {"Device.Reset", 2},
  {"Device.Present", 5}, {"Device.GetBackBuffer", 4}, {"Device.GetRasterStatus", 2}, {"Device.SetGammaRamp", 3}, {"Device.GetGammaRamp", 2},
  {"Device.CreateTexture", 8}, {"Device.CreateVolumeTexture", 9}, {"Device.CreateCubeTexture", 7}, {"Device.CreateVertexBuffer", 6}, {"Device.CreateIndexBuffer", 6},
  {"Device.CreateRenderTarget", 7}, {"Device.CreateDepthStencilSurface", 6}, {"Device.CreateImageSurface", 5}, {"Device.CopyRects", 6}, {"Device.UpdateTexture", 3},
  {"Device.GetFrontBuffer", 2}, {"Device.SetRenderTarget", 3}, {"Device.GetRenderTarget", 2}, {"Device.GetDepthStencilSurface", 2}, {"Device.BeginScene", 1},
  {"Device.EndScene", 1}, {"Device.Clear", 7}, {"Device.SetTransform", 3}, {"Device.GetTransform", 3}, {"Device.MultiplyTransform", 3},
  {"Device.SetViewport", 2}, {"Device.GetViewport", 2}, {"Device.SetMaterial", 2}, {"Device.GetMaterial", 2}, {"Device.SetLight", 3},
  {"Device.GetLight", 3}, {"Device.LightEnable", 3}, {"Device.GetLightEnable", 3}, {"Device.SetClipPlane", 3}, {"Device.GetClipPlane", 3},
  {"Device.SetRenderState", 3}, {"Device.GetRenderState", 3}, {"Device.BeginStateBlock", 1}, {"Device.EndStateBlock", 2}, {"Device.ApplyStateBlock", 2},
  {"Device.CaptureStateBlock", 2}, {"Device.DeleteStateBlock", 2}, {"Device.CreateStateBlock", 3}, {"Device.SetClipStatus", 2}, {"Device.GetClipStatus", 2},
  {"Device.GetTexture", 3}, {"Device.SetTexture", 3}, {"Device.GetTextureStageState", 4}, {"Device.SetTextureStageState", 4}, {"Device.ValidateDevice", 2},
  {"Device.GetInfo", 4}, {"Device.SetPaletteEntries", 3}, {"Device.GetPaletteEntries", 3}, {"Device.SetCurrentTexturePalette", 2}, {"Device.GetCurrentTexturePalette", 2},
  {"Device.DrawPrimitive", 4}, {"Device.DrawIndexedPrimitive", 6}, {"Device.DrawPrimitiveUP", 5}, {"Device.DrawIndexedPrimitiveUP", 9}, {"Device.ProcessVertices", 6},
  {"Device.CreateVertexShader", 5}, {"Device.SetVertexShader", 2}, {"Device.GetVertexShader", 2}, {"Device.DeleteVertexShader", 2}, {"Device.SetVertexShaderConstant", 4},
  {"Device.GetVertexShaderConstant", 4}, {"Device.GetVertexShaderDeclaration", 4}, {"Device.GetVertexShaderFunction", 4}, {"Device.SetStreamSource", 4}, {"Device.GetStreamSource", 4},
  {"Device.SetIndices", 3}, {"Device.GetIndices", 3}, {"Device.CreatePixelShader", 3}, {"Device.SetPixelShader", 2}, {"Device.GetPixelShader", 2},
  {"Device.DeletePixelShader", 2}, {"Device.SetPixelShaderConstant", 4}, {"Device.GetPixelShaderConstant", 4}, {"Device.GetPixelShaderFunction", 4}, {"Device.DrawRectPatch", 4},
  {"Device.DrawTriPatch", 4}, {"Device.DeletePatch", 2},
  /* Texture */
  {"Texture.QueryInterface", 3}, {"Texture.AddRef", 1}, {"Texture.Release", 1}, {"Texture.GetDevice", 2}, {"Texture.SetPrivateData", 5},
  {"Texture.GetPrivateData", 4}, {"Texture.FreePrivateData", 2}, {"Texture.SetPriority", 2}, {"Texture.GetPriority", 1}, {"Texture.PreLoad", 1},
  {"Texture.GetType", 1}, {"Texture.SetLOD", 2}, {"Texture.GetLOD", 1}, {"Texture.GetLevelCount", 1}, {"Texture.GetLevelDesc", 3},
  {"Texture.GetSurfaceLevel", 3}, {"Texture.LockRect", 5}, {"Texture.UnlockRect", 2}, {"Texture.AddDirtyRect", 2},
  /* Surface */
  {"Surface.QueryInterface", 3}, {"Surface.AddRef", 1}, {"Surface.Release", 1}, {"Surface.GetDevice", 2}, {"Surface.SetPrivateData", 5},
  {"Surface.GetPrivateData", 4}, {"Surface.FreePrivateData", 2}, {"Surface.GetContainer", 3}, {"Surface.GetDesc", 2}, {"Surface.LockRect", 4},
  {"Surface.UnlockRect", 1},
  /* Buffer */
  {"Buffer.QueryInterface", 3}, {"Buffer.AddRef", 1}, {"Buffer.Release", 1}, {"Buffer.GetDevice", 2}, {"Buffer.SetPrivateData", 5},
  {"Buffer.GetPrivateData", 4}, {"Buffer.FreePrivateData", 2}, {"Buffer.SetPriority", 2}, {"Buffer.GetPriority", 1}, {"Buffer.PreLoad", 1},
  {"Buffer.GetType", 1}, {"Buffer.Lock", 5}, {"Buffer.Unlock", 1}, {"Buffer.GetDesc", 2},
  /* Cube */
  {"Cube.QueryInterface", 3}, {"Cube.AddRef", 1}, {"Cube.Release", 1}, {"Cube.GetDevice", 2}, {"Cube.SetPrivateData", 5},
  {"Cube.GetPrivateData", 4}, {"Cube.FreePrivateData", 2}, {"Cube.SetPriority", 2}, {"Cube.GetPriority", 1}, {"Cube.PreLoad", 1},
  {"Cube.GetType", 1}, {"Cube.SetLOD", 2}, {"Cube.GetLOD", 1}, {"Cube.GetLevelCount", 1}, {"Cube.GetLevelDesc", 3},
  {"Cube.GetCubeMapSurface", 4}, {"Cube.LockRect", 6}, {"Cube.UnlockRect", 3}, {"Cube.AddDirtyRect", 3},
  /* Input */
  {"Input.QueryInterface", 3}, {"Input.AddRef", 1}, {"Input.Release", 1}, {"Input.CreateDevice", 4}, {"Input.EnumDevices", 5},
  {"Input.GetDeviceStatus", 2}, {"Input.RunControlPanel", 3}, {"Input.Initialize", 3}, {"Input.FindDevice", 4}, {"Input.EnumDevicesBySemantics", 6},
  {"Input.ConfigureDevices", 5},
  /* InputDevice */
  {"InputDevice.QueryInterface", 3}, {"InputDevice.AddRef", 1}, {"InputDevice.Release", 1}, {"InputDevice.GetCapabilities", 2}, {"InputDevice.EnumObjects", 4},
  {"InputDevice.GetProperty", 3}, {"InputDevice.SetProperty", 3}, {"InputDevice.Acquire", 1}, {"InputDevice.Unacquire", 1}, {"InputDevice.GetDeviceState", 3},
  {"InputDevice.GetDeviceData", 5}, {"InputDevice.SetDataFormat", 2}, {"InputDevice.SetEventNotification", 2}, {"InputDevice.SetCooperativeLevel", 3}, {"InputDevice.GetObjectInfo", 4},
  {"InputDevice.GetDeviceInfo", 2}, {"InputDevice.RunControlPanel", 3}, {"InputDevice.Initialize", 4}, {"InputDevice.CreateEffect", 5}, {"InputDevice.EnumEffects", 4},
  {"InputDevice.GetEffectInfo", 3}, {"InputDevice.GetForceFeedbackState", 2}, {"InputDevice.SendForceFeedbackCommand", 2}, {"InputDevice.EnumCreatedEffectObjects", 4}, {"InputDevice.Escape", 2},
  {"InputDevice.Poll", 1}, {"InputDevice.SendDeviceData", 5}, {"InputDevice.EnumEffectsInFile", 5}, {"InputDevice.WriteEffectToFile", 5}, {"InputDevice.BuildActionMap", 4},
  {"InputDevice.SetActionMap", 4}, {"InputDevice.GetImageInfo", 2},
  /* Sound */
  {"Sound.QueryInterface", 3}, {"Sound.AddRef", 1}, {"Sound.Release", 1}, {"Sound.CreateSoundBuffer", 4}, {"Sound.GetCaps", 2},
  {"Sound.DuplicateSoundBuffer", 3}, {"Sound.SetCooperativeLevel", 3}, {"Sound.Compact", 1}, {"Sound.GetSpeakerConfig", 2}, {"Sound.SetSpeakerConfig", 2},
  {"Sound.Initialize", 2},
  /* SoundBuffer */
  {"SoundBuffer.QueryInterface", 3}, {"SoundBuffer.AddRef", 1}, {"SoundBuffer.Release", 1}, {"SoundBuffer.GetCaps", 2}, {"SoundBuffer.GetCurrentPosition", 3},
  {"SoundBuffer.GetFormat", 4}, {"SoundBuffer.GetVolume", 2}, {"SoundBuffer.GetPan", 2}, {"SoundBuffer.GetFrequency", 2}, {"SoundBuffer.GetStatus", 2},
  {"SoundBuffer.Initialize", 3}, {"SoundBuffer.Lock", 8}, {"SoundBuffer.Play", 4}, {"SoundBuffer.SetCurrentPosition", 2}, {"SoundBuffer.SetFormat", 2},
  {"SoundBuffer.SetVolume", 2}, {"SoundBuffer.SetPan", 2}, {"SoundBuffer.SetFrequency", 2}, {"SoundBuffer.Stop", 1}, {"SoundBuffer.Unlock", 5},
  {"SoundBuffer.Restore", 1}, {"SoundBuffer.SetFX", 4}, {"SoundBuffer.AcquireResources", 4}, {"SoundBuffer.GetObjectInPath", 5},
  /* SoundNotify: what SoundBuffer.QueryInterface(IDirectSoundNotify) gives. The recording does not contain its calls, so they must not be logged. */
  {"SoundNotify.QueryInterface", 3}, {"SoundNotify.AddRef", 1}, {"SoundNotify.Release", 1}, {"SoundNotify.SetNotificationPositions", 3},
};
static const short com_first[COM_KINDS + 1] = {0, 16, 113, 132, 143, 157, 176, 187, 219, 230, 254, 258};

/* The log (R3_COMLOG) is a file of 32-bit values. For each call, in this order:
 *   before: 0xC0000000|method id, serial, thread number, clock in ms, return address, all argc arguments
 *   after:  0xD0000000|method id, serial, result (eax)
 * serial is a counter over all calls, so calls inside calls can be matched. Only calls made by the game are logged.
 * Extra data follows the "before" or "after" part of its call: 0xE0000000|argument number<<16|count, then count values from where the argument points.
 * Surface.UnlockRect, unless the lock was read-only (flag 0x10): after the result, 0xE0FF0004, width, height, format, checksum (com_checksum). */
static const struct { short method; unsigned char arg, count, after; } com_extra[] = { {8, 2, 4, 1} /* D3D.GetAdapterDisplayMode */, {13, 3, 53, 1} /* D3D.GetDeviceCaps */, {15, 5, 13, 0} /* D3D.CreateDevice */, {23, 1, 53, 1} /* Device.GetDeviceCaps */, {53, 2, 16, 0} /* Device.SetTransform */, {56, 1, 6, 0} /* Device.SetViewport */, {58, 1, 17, 0} /* Device.SetMaterial */, {60, 2, 26, 0} /* Device.SetLight */ };
static inline unsigned com_checksum(const unsigned char *bits, unsigned pitch, unsigned w, unsigned h) {       /* 32-bit formats only; the game uses no other */
  unsigned s = 2166136261u;
  for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++) s = (s ^ ((const unsigned *)(bits + y * pitch))[x]) * 16777619u;
  return s;
}
#endif
