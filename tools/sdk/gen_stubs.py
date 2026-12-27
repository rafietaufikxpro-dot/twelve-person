"""Generate the stub of the SDK functions the game imports.

The name of an imported function says the types of its arguments; the call sites in
the game say how many arguments it is called with. Put together, they give the
signature: the types in the name are the arguments, and a function that gives
something back has one more type than it has arguments.

The result is a C file that defines the symbols the game asks for, so the game can be
linked against it. The bodies are the ones of item 6 of the roadmap: memory, threads,
mutexes and time. The functions of the other namespaces get a body that reports the
call and returns, so a missing one is noticed instead of ignored.

Run: python tools/sdk/gen_stubs.py [--out runtime/nn/nn_stubs.c]
"""
import argparse
import collections
import subprocess
import sys
from pathlib import Path

from returns import RETURNS

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parent / 'lifter'))
sys.path.insert(0, str(HERE))

# The toolchain's own demangler reads the names, so the signatures are the ones the
# compiler wrote and not what a reader of the mangling guessed.
CFILT = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-c++filt.exe'


def demangle_all(symbols):
    """The names of the symbols, as the toolchain's demangler reads them.

    The names are read in small groups, because the command line of Windows has a
    limit on how long it can be.
    """
    if not symbols:
        return {}
    out = {}
    symbols = list(symbols)
    for i in range(0, len(symbols), 40):
        group = symbols[i:i + 40]
        p = subprocess.run([CFILT] + group, capture_output=True, text=True)
        for symbol, name in zip(group, p.stdout.splitlines()):
            out[symbol] = name
    return out


def split_signature(name):
    """The name, the return type and the argument types of a demangled name.

    The demangler writes the return type before the name when the function gives
    something back, and leaves it out when the function gives nothing.
    """
    if '(' not in name:
        return name, 'void', []
    head, _, rest = name.partition('(')
    args_text = rest.rsplit(')', 1)[0]
    ret = 'void'
    # the return type is separated from the name by a space; a name with a space in
    # it (an operator) does not have one
    if ' ' in head:
        maybe_ret, _, maybe_name = head.rpartition(' ')
        if maybe_ret and ' ' not in maybe_ret and not maybe_ret.startswith('operator'):
            ret = maybe_ret
            head = maybe_name
    args = []
    depth = 0
    current = ''
    for ch in args_text:
        if ch == ',' and depth == 0:
            args.append(current.strip())
            current = ''
            continue
        if ch in '(<[':
            depth += 1
        elif ch in ')>]':
            depth -= 1
        current += ch
    if current.strip():
        args.append(current.strip())
    # the return type is written before the name, separated by a space
    parts = head.rsplit(' ', 1)
    if len(parts) == 2 and parts[1].startswith('operator'):
        return head, 'void', args
    if len(parts) == 2:
        return parts[1], parts[0], args
    return head, 'void', args

SYMBOLS = Path(r'D:/Games/onetwoswitch-recomp/config/sdk_symbols.tsv')
COUNTS = Path(r'D:/Games/onetwoswitch-recomp/build/argcounts.txt')

# The C spelling of the types the SDK uses. A type that is not known becomes a
# pointer to void, which is what the ABI does with it anyway.
CTYPES = {
    'nn::TimeSpan': 'nn_TimeSpan',
    'nn::Tick': 'nn_Tick',
    'nn::Result': 'nn_Result',
    'nn::os::TlsSlot': 'nn_os_TlsSlot',
    'void': 'void',
    'bool': 'bool',
    'char': 'char',
    'signed char': 'signed char',
    'unsigned char': 'unsigned char',
    'short': 'short',
    'unsigned short': 'unsigned short',
    'int': 'int',
    'unsigned int': 'unsigned int',
    'long': 'long',
    'unsigned long': 'unsigned long',
    'long long': 'long long',
    'unsigned long long': 'unsigned long long',
    'float': 'float',
    'double': 'double',
    'void*': 'void*',
    '...': '...',
}

# The bodies of the functions the runtime implements for real. The value is the C
# statement that does the work; the arguments come in as a0, a1 and so on.
# The bodies that take a pointer or a number. The value is the C statement; the
# arguments come in as a0, a1 and so on, and a body that needs a pointer says so.
# The bodies of the symbols that are not C++. The loader of NVN gives the function
# the game asks for; the rest of the C API is answered for now.
C_BODIES = {
    'nvnBootstrapLoader': 'return (uint64_t)(uintptr_t)nvn_bootstrap_loader((const char *)guest_ptr(a0));',
    'nnResultIsSuccess': 'return 1;',
    'nnResultIsFailure': 'return 0;',
}

# The arguments that are pointers into the guest's own memory. The guest's memory
# lives at an offset from the address the guest expects, so these pointers have to
# be translated before the host can use them; the pointers to objects the runtime
# made (a mutex, an audio voice) are used as they are.
#
# The value is the list of the argument numbers (a0, a1, ...) that are guest pointers.
GUEST_POINTERS = {
    # nn::fs: the paths are strings of the guest, the out-parameters are its memory
    'OpenFile': [0, 1], 'CreateFile': [0], 'DeleteFile': [0], 'CreateDirectory': [0],
    'GetFileSize': [0], 'ReadFile': [0, 3], 'ReadFile/4': [2], 'WriteFile': [2],
    'GetEntryType': [0, 1], 'GetDirectoryEntryCount': [0],
    'ReadDirectory': [0, 1], 'OpenDirectory': [0, 1], 'Unmount': [0],
    'MountRom': [0], 'MountSaveData': [0], 'QueryMountRomCacheSize': [0],
    # nn::hid: the states the guest owns
    'DisconnectNpad': [0], 'SwapNpadAssignment': [0, 1],
    'GetPlayerLedPattern': [0], 'GetNpadStyleSet': [0],
    'GetNpadControllerColor': [0, 1], 'SendVibrationValue': [0, 1],
    'GetNpadState/2': [0, 1], 'GetTouchScreenStates/2': [0],
    # nn::audio: all guest-allocated structs, parameters, and buffers
    'InitializeAudioOutParameter': [0],
    'OpenDefaultAudioOut': [0, 1],
    'CloseAudioOut': [0],
    'StartAudioOut': [0],
    'StopAudioOut': [0],
    'SetAudioOutVolume': [0],
    'GetAudioOutSampleRate': [0],
    'GetAudioOutChannelCount': [0],
    'GetAudioOutSampleFormat': [0],
    'GetAudioOutPlayedSampleCount': [0],
    'SetAudioOutBufferInfo': [0, 1],
    'GetAudioOutBufferDataPointer': [0],
    'GetAudioOutBufferDataSize': [0],
    'AppendAudioOutBuffer': [0, 1],
    'GetReleasedAudioOutBuffer': [0],
    'InitializeAudioRendererParameter': [0],
    'IsValidAudioRendererParameter': [0],
    'GetAudioRendererWorkBufferSize': [0],
    'GetAudioRendererConfigWorkBufferSize': [0],
    'OpenAudioRenderer': [0, 1, 2, 3],
    'RequestUpdateAudioRenderer': [1],
    'GetAudioRendererElapsedFrameCount': [0],
    'InitializeAudioRendererConfig': [0, 1, 2],
    'AcquireMemoryPool': [0, 1, 2],
    'ReleaseMemoryPool': [0, 1],
    'GetMemoryPoolState': [0],
    'IsMemoryPoolAttached': [0],
    'RequestAttachMemoryPool': [0],
    'RequestDetachMemoryPool': [0],
    'AcquireVoiceSlot': [0, 1, 6],
    'ReleaseVoiceSlot': [0, 1],
    'AppendWaveBuffer': [0, 1],
    'GetReleasedWaveBuffer': [0],
    'GetVoicePlayState': [0],
    'SetVoicePlayState': [0],
    'GetVoicePlayedSampleCount': [0],
    'SetVoiceVolume': [0],
    'SetVoicePitch': [0],
    'SetVoicePriority': [0],
    'SetVoiceDestination': [0, 1, 2],
    'SetVoiceMixVolume': [0, 1],
    'SetVoiceSrcQuality': [0],
    'SetVoiceBiquadFilterParameter': [0, 2],
    'IsVoiceValid': [0],
    'IsVoiceDroppedFlagOn': [0],
    'GetVoiceNodeId': [0],
    'AcquireSubMix': [0, 1],
    'ReleaseSubMix': [0, 1],
    'SetSubMixVolume': [0],
    'SetSubMixDestination': [0, 1, 2],
    'SetSubMixMixVolume': [0, 1],
    'GetSubMixNodeId': [0],
    'AcquireFinalMix': [0, 1],
    'ReleaseFinalMix': [0, 1],
    'AddDeviceSink': [0, 1, 2, 5],
    'GetSinkNodeId': [0],
    'SetDownMixParameter': [0, 1],
    'SetDownMixParameterEnabled': [0],
    'AcquireAudioDeviceNotificationForOutput': [0],
    'GetActiveAudioDeviceName': [0],
    'ListAudioDeviceName': [0],
    'GetAudioDeviceOutputVolume': [0],
    'SetAudioDeviceOutputVolume': [0],
}

# The functions that give the guest a pointer to its own memory. The host pointer
# has to go back as the guest's address, or the guest would use the host's.
GUEST_POINTER_RESULTS = {
    'GetAudioOutBufferDataPointer',
    'GetReleasedAudioOutBuffer',
    'GetReleasedWaveBuffer',
    'GetAudioRendererBufferDataPointer',
    'GetAudioRendererWorkBufferPointer',
    'GetAudioRendererConfigWorkBufferPointer',
    'GetWaveBufferDataPointer',
    'GetVoiceWorkBufferPointer',
}

REAL_BODIES = {
    'GetSystemTick': 'return nn_stub_system_tick();',
    'GetSystemTickFrequency': 'return nn_stub_system_tick_frequency();',
    'SleepThread': 'nn_stub_sleep((int64_t)a0);',
    'YieldThread': 'nn_stub_sleep(0);',
    'ConvertToTick': 'return (int64_t)(a0 * 19200LL / 1000000000LL);',
    'ConvertToTimeSpan': 'return (int64_t)(a0 * 1000000000LL / 19200LL);',

    'InitializeMutex': 'nn_stub_mutex_init((void **)a0);',
    'FinalizeMutex': 'nn_stub_mutex_finalize((void *)a0);',
    'LockMutex': 'return nn_stub_mutex_lock((void *)a0);',
    'TryLockMutex': 'return nn_stub_mutex_try_lock((void *)a0);',
    'UnlockMutex': 'nn_stub_mutex_unlock((void *)a0);',

    'InitializeEvent': 'nn_stub_event_init((void **)a0);',
    'FinalizeEvent': 'nn_stub_event_finalize((void *)a0);',
    'ClearEvent': 'nn_stub_event_clear((void *)a0);',
    'SignalEvent': 'nn_stub_event_signal((void *)a0);',
    'WaitEvent': 'return nn_stub_event_wait((void *)a0, -1);',
    'TryWaitEvent': 'return nn_stub_event_wait((void *)a0, 0);',
    'TimedWaitEvent': 'return nn_stub_event_wait((void *)a0, (int64_t)a1);',

    'CreateThread': 'nn_stub_thread_create((void **)a0, '
                    '(void (*)(void *, void *))a1, (void *)a2, (size_t)a3, (int)a4);',
    'StartThread': 'nn_stub_thread_start((void *)a0);',
    'DestroyThread': 'nn_stub_thread_destroy((void *)a0);',
    'WaitThread': 'nn_stub_thread_wait((void *)a0, -1);',
    'TryWaitThread': 'return nn_stub_thread_try_wait((void *)a0);',

    # ---- nn::fs ----
    'OpenFile': 'return nnfs_open_file((const char *)a1, ((int)a2 & 2) != 0, (int64_t *)a0) ? 0 : 0x202;',
    'CloseFile': 'nnfs_close_file((int64_t)a0);',
    'FlushFile': 'return nnfs_flush_file((int64_t)a0) ? 0 : 0x202;',
    'SetFileSize': 'return nnfs_set_file_size((int64_t)a0, (int64_t)a1) ? 0 : 0x202;',
    'CreateFile': 'return nnfs_create_file((const char *)a0, (int64_t)a1) ? 0 : 0x202;',
    'DeleteFile': 'return nnfs_delete_file((const char *)a0) ? 0 : 0x202;',
    'CreateDirectory': 'return nnfs_create_directory((const char *)a0) ? 0 : 0x202;',
    'GetFileSize': 'return nnfs_get_file_size((int64_t *)a0, (int64_t)a1) ? 0 : 0x202;',
    'ReadFile': 'return nnfs_read_file_out((uint64_t *)a0, (int64_t)a1, (int64_t)a2, '
                '(void *)a3, (uint64_t)a4) ? 0 : 0x202;',
    # the form of reading a file that does not give the number of bytes
    'ReadFile/4': 'return nnfs_read_file_no_count((int64_t)a0, (int64_t)a1, (void *)a2, '
                  '(uint64_t)a3) ? 0 : 0x202;',
    'WriteFile': 'return nnfs_write_file_out((int64_t)a0, (int64_t)a1, (const void *)a2, '
                 '(uint64_t)a3, NULL) ? 0 : 0x202;',
    'GetEntryType': 'return nnfs_get_entry_type((int64_t *)a0, (const char *)a1) ? 0 : 0x202;',
    'GetDirectoryEntryCount': 'return nnfs_get_directory_count((int64_t *)a0, (int64_t)a1) ? 0 : 0x202;',
    'ReadDirectory': 'return nnfs_read_directory_out((int64_t *)a0, (void *)a1, '
                     '(int64_t)a2, (int64_t)a3) ? 0 : 0x202;',
    'OpenDirectory': 'return nnfs_open_directory_out((int64_t *)a0, (const char *)a1) ? 0 : 0x202;',
    'CloseDirectory': 'nnfs_close_directory((int64_t)a0);',
    'Unmount': 'nnfs_unmount((const char *)a0);',
    'MountRom': 'return nnfs_mount_rom((const char *)a0) ? 0 : 0x202;',
    'MountSaveData': 'return nnfs_mount_save_data((const char *)a0) ? 0 : 0x202;',
    'QueryMountRomCacheSize': 'return nnfs_query_rom_cache_size((uint64_t *)a0) ? 0 : 0x202;',

    # ---- nn::hid ----
    'InitializeNpad': 'nnhid_init();',
    'InitializeTouchScreen': 'nnhid_init();',
    'DisconnectNpad': 'nnhid_disconnect((uint32_t)*(const uint32_t *)a0);',
    'SwapNpadAssignment': 'nnhid_swap((uint32_t)*(const uint32_t *)a0, '
                          '(uint32_t)*(const uint32_t *)a1);',
    'IsVibrationPermitted': 'return nnhid_vibration_permitted();',
    'GetPlayerLedPattern': 'return nnhid_led((uint32_t)*(const uint32_t *)a0);',
    'GetNpadStyleSet': 'return nnhid_style((uint32_t)*(const uint32_t *)a0);',
    'GetNpadControllerColor': 'return nnhid_get_colour((void *)a0, '
                              '(uint32_t)*(const uint32_t *)a1);',
    'SendVibrationValue': 'nnhid_send_vibration((const void *)a0, (const void *)a1);',
    # the state of a controller: the same body for every style
    'GetNpadState/2': 'nnhid_get_npad_state((void *)a0, '
                       '(uint32_t)*(const uint32_t *)a1);',
    'GetTouchScreenStates/2': 'nnhid_get_touch_states((void *)a0, (int32_t)a1);',

    # nn::os::AllocateMemoryBlock(out, size) gives the block's address through its
    # pointer and a Result, not as its return value
    'AllocateMemoryBlock': 'return nn_stub_allocate_memory_block(a0, (size_t)a1);',
    'SetMemoryHeapSize': 'return nn_stub_set_heap_size((size_t)a0);',
    'QueryMemoryInfo': 'return nn_stub_query_memory_info(a0);',
    'AllocateFromExpHeap': 'return nn_stub_allocate_block((size_t)a1, 16);',
    'AllocateFromFrameHeap': 'return nn_stub_allocate_block((size_t)a1, 16);',
    'AllocateFromUnitHeap': 'return nn_stub_allocate_block((size_t)a0, 16);',
    'FreeToExpHeap': 'nn_stub_free((void *)a1);',
    'FreeToUnitHeap': 'nn_stub_free((void *)a1);',

    # ---- nn::audio (item 10) ----
    'InitializeAudioOutParameter':
        'nnaudio_initialize_audio_out_parameter((void *)a0);',
    'OpenDefaultAudioOut':
        'return nnaudio_open_default_audio_out((void *)a0, (const void *)a1);',
    'CloseAudioOut': 'return nnaudio_close_audio_out((void *)a0);',
    'StartAudioOut': 'return nnaudio_start_audio_out((void *)a0);',
    'StopAudioOut': 'return nnaudio_stop_audio_out((void *)a0);',
    'SetAudioOutVolume':
        'nnaudio_set_audio_out_volume((void *)a0, '
        'a1);',
    'GetAudioOutSampleRate':
        'return nnaudio_get_audio_out_sample_rate((const void *)a0);',
    'GetAudioOutChannelCount':
        'return nnaudio_get_audio_out_channel_count((const void *)a0);',
    'GetAudioOutSampleFormat':
        'return nnaudio_get_audio_out_sample_format((const void *)a0);',
    'GetAudioOutPlayedSampleCount':
        'return nnaudio_get_audio_out_played_sample_count((const void *)a0);',
    'SetAudioOutBufferInfo':
        'nnaudio_set_audio_out_buffer_info((void *)a0, (void *)a1, '
        '(size_t)a2, (size_t)a3);',
    'GetAudioOutBufferDataPointer':
        'return nnaudio_get_audio_out_buffer_data_pointer((const void *)a0);',
    'GetAudioOutBufferDataSize':
        'return nnaudio_get_audio_out_buffer_data_size((const void *)a0);',
    'AppendAudioOutBuffer':
        'return nnaudio_append_audio_out_buffer((void *)a0, (void *)a1);',
    'GetReleasedAudioOutBuffer':
        'return nnaudio_get_released_audio_out_buffer((void *)a0);',

    'InitializeAudioRendererParameter':
        'nnaudio_initialize_renderer_parameter((void *)a0);',
    'IsValidAudioRendererParameter':
        'return nnaudio_is_valid_renderer_parameter((const void *)a0);',
    'GetAudioRendererWorkBufferSize':
        'return nnaudio_renderer_work_buffer_size((const void *)a0);',
    'GetAudioRendererConfigWorkBufferSize':
        'return nnaudio_renderer_config_work_buffer_size((const void *)a0);',
    'OpenAudioRenderer':
        'return nnaudio_open_renderer((uint64_t *)a0, (void *)a1, '
        '(const void *)a2, (void *)a3, (size_t)a4);',
    'CloseAudioRenderer': 'return nnaudio_close_renderer((uint64_t)a0);',
    'StartAudioRenderer': 'return nnaudio_start_renderer((uint64_t)a0);',
    'StopAudioRenderer': 'return nnaudio_stop_renderer((uint64_t)a0);',
    'ExecuteAudioRendererRendering':
        'return nnaudio_execute_rendering((uint64_t)a0);',
    'RequestUpdateAudioRenderer':
        'return nnaudio_request_update((uint64_t)a0, (const void *)a1);',
    'GetAudioRendererElapsedFrameCount':
        'return nnaudio_elapsed_frames((const void *)a0);',
    'InitializeAudioRendererConfig':
        'nnaudio_initialize_renderer_config((void *)a0, (const void *)a1, '
        '(void *)a2, (size_t)a3);',

    'AcquireMemoryPool':
        'return nnaudio_acquire_memory_pool((void *)a0, (void *)a1, (void *)a2, '
        '(size_t)a3);',
    'ReleaseMemoryPool':
        'return nnaudio_release_memory_pool((void *)a0, (void *)a1);',
    'GetMemoryPoolState': 'return nnaudio_get_memory_pool_state((const void *)a0);',
    'IsMemoryPoolAttached':
        'return nnaudio_is_memory_pool_attached((const void *)a0);',
    'RequestAttachMemoryPool':
        'return nnaudio_request_attach_memory_pool((void *)a0);',
    'RequestDetachMemoryPool':
        'return nnaudio_request_detach_memory_pool((void *)a0);',

    'AcquireVoiceSlot':
        'return nnaudio_acquire_voice_slot((void *)a0, (void *)a1, (int)a2, '
        '(int)a3, (int)a4, (int)a5, (const void *)a6, (size_t)a7);',
    'ReleaseVoiceSlot':
        'return nnaudio_release_voice_slot((void *)a0, (void *)a1);',
    'AppendWaveBuffer':
        'nnaudio_append_wave_buffer((void *)a0, (const void *)a1);',
    'GetReleasedWaveBuffer':
        'return nnaudio_get_released_wave_buffer((void *)a0);',
    'GetVoicePlayState': 'return nnaudio_get_voice_play_state((const void *)a0);',
    'SetVoicePlayState': 'nnaudio_set_voice_play_state((void *)a0, (int)a1);',
    'GetVoicePlayedSampleCount':
        'return nnaudio_get_voice_played_sample_count((const void *)a0);',
    'SetVoiceVolume':
        'nnaudio_set_voice_volume((void *)a0, '
        'a1);',
    'SetVoicePitch':
        'nnaudio_set_voice_pitch((void *)a0, '
        'a1);',
    'SetVoicePriority': 'nnaudio_set_voice_priority((void *)a0, (int)a1);',
    'SetVoiceDestination':
        'nnaudio_set_voice_destination((void *)a0, (void *)a1, (void *)a2);',
    'SetVoiceMixVolume':
        'nnaudio_set_voice_mix_volume((void *)a0, (void *)a1, '
        'a2, (int)a3, (int)a4);',
    'SetVoiceSrcQuality':
        'nnaudio_set_voice_src_quality((void *)a0, (int)a1);',
    'SetVoiceBiquadFilterParameter':
        'nnaudio_set_voice_biquad_filter((void *)a0, (int)a1, (const void *)a2);',
    'IsVoiceValid': 'return nnaudio_is_voice_valid((const void *)a0);',
    'IsVoiceDroppedFlagOn': 'return nnaudio_is_voice_dropped((const void *)a0);',
    'GetVoiceNodeId': 'return nnaudio_get_voice_node_id((const void *)a0);',

    'AcquireSubMix':
        'return nnaudio_acquire_sub_mix((void *)a0, (void *)a1, (int)a2, (int)a3);',
    'ReleaseSubMix':
        'return nnaudio_release_sub_mix((void *)a0, (void *)a1);',
    'SetSubMixVolume':
        'nnaudio_set_sub_mix_volume((void *)a0, '
        'a1);',
    'SetSubMixDestination':
        'nnaudio_set_sub_mix_destination((void *)a0, (void *)a1, (void *)a2);',
    'SetSubMixMixVolume':
        'nnaudio_set_sub_mix_mix_volume((void *)a0, (void *)a1, '
        'a2, (int)a3, (int)a4);',
    'GetSubMixNodeId': 'return nnaudio_get_sub_mix_node_id((const void *)a0);',
    'AcquireFinalMix':
        'return nnaudio_acquire_final_mix((void *)a0, (void *)a1, (int)a2);',
    'ReleaseFinalMix':
        'return nnaudio_release_final_mix((void *)a0, (void *)a1);',

    'AddDeviceSink':
        'nnaudio_add_device_sink((void *)a0, (void *)a1, (void *)a2, '
        '(const char *)a5);',
    'GetSinkNodeId': 'return nnaudio_get_sink_node_id((const void *)a0);',
    'SetDownMixParameter':
        'nnaudio_set_down_mix_parameter((void *)a0, (const void *)a1);',
    'SetDownMixParameterEnabled':
        'nnaudio_set_down_mix_parameter_enabled((void *)a0, (int)a1);',

    'AcquireAudioDeviceNotificationForOutput':
        'return nnaudio_acquire_device_notification((void *)a0);',
    'GetActiveAudioDeviceName':
        'return nnaudio_get_active_device_name((void *)a0);',
    'GetActiveAudioDeviceChannelCountForOutput':
        'return nnaudio_get_active_device_channel_count();',
    'ListAudioDeviceName':
        'return nnaudio_list_device_name((void *)a0, (int)a1);',
    'GetAudioDeviceOutputVolume':
        'return nnaudio_get_device_output_volume((const void *)a0);',
    'SetAudioDeviceOutputVolume':
        'nnaudio_set_device_output_volume((const void *)a0, '
        'a1);',
    'GetSampleByteSize': 'return nnaudio_get_sample_byte_size((int)a0);',
}


def ctype(name):
    """The C type for a type from the mangled name."""
    if not name:
        return 'void'
    if name in CTYPES:
        return CTYPES[name]
    # a pointer to something: the name is the thing it points at
    if name.endswith('*'):
        inner = name[:-1]
        if inner in CTYPES:
            return CTYPES[inner] + '*'
        # a class in the SDK: the runtime has a block of memory for it
        return 'void*'
    # a class by value: the game only passes handles around, so a pointer is close
    if name.startswith('nn::'):
        return 'void*'
    return 'void*'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default='',
                    help='where to write; the default is runtime/nn/nn_stubs.c')
    options = ap.parse_args()

    rows = []
    for line in SYMBOLS.read_text(encoding='utf-8').splitlines():
        if not line.strip():
            continue
        symbol, ns, meth = line.split('\t')
        # only the SDK is stubbed here; the other namespaces belong to the game and
        # to the libraries it ships with
        if ns != 'nn':
            continue
        rows.append((symbol, ns, meth))

    names = demangle_all([r[0] for r in rows])

    # the symbols that are not C++ also have to be there: the C API of the SDK
    # (nnos, nnsocket, nnssl), the loader of NVN, and the libraries the game ships
    # with (glslc, nvgr)
    # libc is already on the host: stubbing it stops the game (see AGENT.md), so the
    # symbols in config/libc_symbols.txt are never given a body here
    libc = set()
    libc_path = Path(r'D:/Games/onetwoswitch-recomp/config/libc_symbols.txt')
    if libc_path.exists():
        for line in libc_path.read_text(encoding='utf-8').splitlines():
            if line.strip():
                libc.add(line.strip())

    c_symbols = []
    c_path = Path(r'D:/Games/onetwoswitch-recomp/config/c_symbols.txt')
    if c_path.exists():
        for line in c_path.read_text(encoding='utf-8').splitlines():
            line = line.strip()
            if line and line not in ('nnMain',) and line not in libc:
                c_symbols.append(line)

    # the call sites say how many arguments each function is called with; the file
    # is keyed by the address of the call target, so the counts are not used here
    print('%d symbols' % (len(rows) + len(c_symbols)), file=sys.stderr)

    out = []
    out.append('/* The stub of the SDK functions the game imports.')
    out.append(' *')
    out.append(' * This file is generated by tools/sdk/gen_stubs.py, so do not edit it.')
    out.append(' * The bodies are in nn_stubs_impl.c; this file only has the signatures')
    out.append(' * and the calls, so the symbols are exactly the ones the game asks for.')
    out.append(' */')
    out.append('#include "nn_stub.h"')
    out.append('#include "nnfs.h"')
    out.append('#include "nnhid.h"')
    out.append('#include "nnaudio.h"')
    out.append('#include "../nvn/nvn.h"')
    out.append('#include <stdint.h>')
    out.append('#include <stdbool.h>')
    out.append('')
    out.append('/* The bodies of the functions the runtime implements for real. */')
    out.append('int64_t nn_stub_system_tick(void);')
    out.append('int64_t nn_stub_system_tick_frequency(void);')
    out.append('void nn_stub_sleep(int64_t nanoseconds);')
    out.append('void nn_stub_mutex_init(void **handle);')
    out.append('void nn_stub_mutex_finalize(void *handle);')
    out.append('int nn_stub_mutex_lock(void *handle);')
    out.append('int nn_stub_mutex_try_lock(void *handle);')
    out.append('void nn_stub_mutex_unlock(void *handle);')
    out.append('void nn_stub_event_init(void **handle);')
    out.append('void nn_stub_event_finalize(void *handle);')
    out.append('void nn_stub_event_clear(void *handle);')
    out.append('void nn_stub_event_signal(void *handle);')
    out.append('int nn_stub_event_wait(void *handle, int64_t timeout_ns);')
    out.append('void *nn_stub_thread_create(void **thread, void (*entry)(void *, void *),')
    out.append('                           void *argument, size_t stack_size, int priority);')
    out.append('void nn_stub_thread_start(void *thread);')
    out.append('void nn_stub_thread_destroy(void *thread);')
    out.append('int nn_stub_thread_wait(void *thread, int64_t timeout_ns);')
    out.append('int nn_stub_thread_try_wait(void *thread);')
    out.append('void *nn_stub_allocate_block(size_t size, size_t alignment);')
    out.append('void nn_stub_free(void *p);')
    out.append('int32_t nn_stub_allocate_memory_block(uint64_t out, size_t size);')
    out.append('int32_t nn_stub_set_heap_size(size_t size);')
    out.append('int32_t nn_stub_query_memory_info(uint64_t out);')
    out.append('')
    out.append('/* The filesystem of the guest. */')
    out.append('int nnfs_open_file(const char *path, int write, int64_t *out_handle);')
    out.append('int nnfs_get_file_size(int64_t *out_size, int64_t handle);')
    out.append('int nnfs_read_file_out(uint64_t *out_read, int64_t handle,')
    out.append('                       int64_t offset, void *buffer, uint64_t size);')
    out.append('int nnfs_read_file_no_count(int64_t handle, int64_t offset,')
    out.append('                           void *buffer, uint64_t size);')
    out.append('int nnfs_write_file_out(int64_t handle, int64_t offset,')
    out.append('                        const void *buffer, uint64_t size,')
    out.append('                        uint64_t *out_written);')
    out.append('int nnfs_get_entry_type(int64_t *out_type, const char *path);')
    out.append('int nnfs_get_directory_count(int64_t *out_count, int64_t handle);')
    out.append('int nnfs_read_directory_out(int64_t *out_read, void *entries,')
    out.append('                            int64_t handle, int64_t count);')
    out.append('int nnfs_open_directory_out(int64_t *out_handle, const char *path);')
    out.append('int nnfs_close_file(int64_t handle);')
    out.append('int64_t nnfs_file_size(int64_t handle);')
    out.append('int nnfs_read_file(int64_t handle, int64_t offset, void *buffer,')
    out.append('                   uint64_t size, uint64_t *out_read);')
    out.append('int nnfs_write_file(int64_t handle, int64_t offset, const void *buffer,')
    out.append('                    uint64_t size, uint64_t *out_written);')
    out.append('int nnfs_flush_file(int64_t handle);')
    out.append('int nnfs_set_file_size(int64_t handle, int64_t size);')
    out.append('int nnfs_open_directory(const char *path, char *out_path, size_t out_size);')
    out.append('int nnfs_close_directory(int64_t handle);')
    out.append('int nnfs_directory_count(int64_t handle);')
    out.append('int nnfs_read_directory(int64_t handle, void *entries, int64_t count,')
    out.append('                        int64_t *out_read);')
    out.append('int nnfs_entry_type(const char *path, int64_t *out_type);')
    out.append('int nnfs_create_file(const char *path, int64_t size);')
    out.append('int nnfs_delete_file(const char *path);')
    out.append('int nnfs_create_directory(const char *path);')
    out.append('int nnfs_mount_rom(const char *name);')
    out.append('int nnfs_mount_save_data(const char *name);')
    out.append('int nnfs_unmount(const char *name);')
    out.append('int nnfs_query_rom_cache_size(uint64_t *out_size);')
    out.append('')
    out.append('/* The input of the guest. */')
    out.append('int nnhid_init(void);')
    out.append('int nnhid_get_npad_state(void *state, uint32_t player);')
    out.append('int nnhid_get_touch_states(void *state, int32_t count);')
    out.append('void nnhid_vibrate(uint32_t player, float low, float high);')
    out.append('void nnhid_disconnect(uint32_t player);')
    out.append('void nnhid_swap(uint32_t a, uint32_t b);')
    out.append('uint32_t nnhid_style(uint32_t player);')
    out.append('uint32_t nnhid_led(uint32_t player);')
    out.append('int nnhid_vibration_permitted(void);')
    out.append('int nnhid_get_colour(void *colour, uint32_t player);')
    out.append('int nnhid_send_vibration(const void *device, const void *value);')
    out.append('')
    out.append('/* The sound of the guest. */')
    out.append('void nnaudio_initialize_audio_out_parameter(void *parameter);')
    out.append('int nnaudio_open_default_audio_out(void *audio_out, const void *parameter);')
    out.append('int nnaudio_close_audio_out(void *audio_out);')
    out.append('int nnaudio_start_audio_out(void *audio_out);')
    out.append('int nnaudio_stop_audio_out(void *audio_out);')
    out.append('void nnaudio_set_audio_out_volume(void *audio_out, float volume);')
    out.append('uint32_t nnaudio_get_audio_out_sample_rate(const void *audio_out);')
    out.append('uint32_t nnaudio_get_audio_out_channel_count(const void *audio_out);')
    out.append('int nnaudio_get_audio_out_sample_format(const void *audio_out);')
    out.append('int64_t nnaudio_get_audio_out_played_sample_count(const void *audio_out);')
    out.append('void nnaudio_set_audio_out_buffer_info(void *buffer, void *data,')
    out.append('                                        size_t capacity, size_t size);')
    out.append('void *nnaudio_get_audio_out_buffer_data_pointer(const void *buffer);')
    out.append('size_t nnaudio_get_audio_out_buffer_data_size(const void *buffer);')
    out.append('int nnaudio_append_audio_out_buffer(void *audio_out, void *buffer);')
    out.append('void *nnaudio_get_released_audio_out_buffer(void *audio_out);')
    out.append('void nnaudio_initialize_renderer_parameter(void *parameter);')
    out.append('int nnaudio_is_valid_renderer_parameter(const void *parameter);')
    out.append('uint64_t nnaudio_renderer_work_buffer_size(const void *parameter);')
    out.append('uint64_t nnaudio_renderer_config_work_buffer_size(const void *parameter);')
    out.append('int nnaudio_open_renderer(uint64_t *handle, void *event,')
    out.append('                         const void *parameter, void *work_buffer,')
    out.append('                         size_t work_size);')
    out.append('int nnaudio_close_renderer(uint64_t handle);')
    out.append('int nnaudio_start_renderer(uint64_t handle);')
    out.append('int nnaudio_stop_renderer(uint64_t handle);')
    out.append('int nnaudio_execute_rendering(uint64_t handle);')
    out.append('int nnaudio_request_update(uint64_t handle, const void *config);')
    out.append('int64_t nnaudio_elapsed_frames(const void *config);')
    out.append('void nnaudio_initialize_renderer_config(void *config, const void *parameter,')
    out.append('                                        void *work_buffer, size_t work_size);')
    out.append('int nnaudio_acquire_memory_pool(void *config, void *pool, void *memory,')
    out.append('                                size_t size);')
    out.append('int nnaudio_release_memory_pool(void *config, void *pool);')
    out.append('int nnaudio_get_memory_pool_state(const void *pool);')
    out.append('int nnaudio_is_memory_pool_attached(const void *pool);')
    out.append('int nnaudio_request_attach_memory_pool(void *pool);')
    out.append('int nnaudio_request_detach_memory_pool(void *pool);')
    out.append('int nnaudio_acquire_voice_slot(void *config, void *voice, int node_id,')
    out.append('                                int sample_rate, int format,')
    out.append('                                int channel_count, const void *work,')
    out.append('                                size_t work_size);')
    out.append('int nnaudio_release_voice_slot(void *config, void *voice);')
    out.append('void nnaudio_append_wave_buffer(void *voice, const void *wave_buffer);')
    out.append('void *nnaudio_get_released_wave_buffer(void *voice);')
    out.append('int nnaudio_get_voice_play_state(const void *voice);')
    out.append('void nnaudio_set_voice_play_state(void *voice, int state);')
    out.append('int64_t nnaudio_get_voice_played_sample_count(const void *voice);')
    out.append('void nnaudio_set_voice_volume(void *voice, float volume);')
    out.append('void nnaudio_set_voice_pitch(void *voice, float pitch);')
    out.append('void nnaudio_set_voice_priority(void *voice, int priority);')
    out.append('void nnaudio_set_voice_destination(void *config, void *voice,')
    out.append('                                     void *destination);')
    out.append('void nnaudio_set_voice_mix_volume(void *voice, void *destination,')
    out.append('                                   float volume, int input_index,')
    out.append('                                   int output_index);')
    out.append('void nnaudio_set_voice_src_quality(void *voice, int quality);')
    out.append('void nnaudio_set_voice_biquad_filter(void *voice, int index,')
    out.append('                                     const void *parameter);')
    out.append('int nnaudio_is_voice_valid(const void *voice);')
    out.append('int nnaudio_is_voice_dropped(const void *voice);')
    out.append('int nnaudio_get_voice_node_id(const void *voice);')
    out.append('int nnaudio_acquire_sub_mix(void *config, void *sub_mix, int node_id,')
    out.append('                            int count);')
    out.append('int nnaudio_release_sub_mix(void *config, void *sub_mix);')
    out.append('void nnaudio_set_sub_mix_volume(void *sub_mix, float volume);')
    out.append('void nnaudio_set_sub_mix_destination(void *config, void *sub_mix,')
    out.append('                                     void *destination);')
    out.append('void nnaudio_set_sub_mix_mix_volume(void *sub_mix, void *destination,')
    out.append('                                    float volume, int input_index,')
    out.append('                                    int output_index);')
    out.append('int nnaudio_get_sub_mix_node_id(const void *sub_mix);')
    out.append('int nnaudio_acquire_final_mix(void *config, void *final_mix, int count);')
    out.append('int nnaudio_release_final_mix(void *config, void *final_mix);')
    out.append('void nnaudio_add_device_sink(void *config, void *sink, void *final_mix,')
    out.append('                             const char *device_name);')
    out.append('int nnaudio_get_sink_node_id(const void *sink);')
    out.append('void nnaudio_set_down_mix_parameter(void *sink, const void *parameter);')
    out.append('void nnaudio_set_down_mix_parameter_enabled(void *sink, int enabled);')
    out.append('int nnaudio_acquire_device_notification(void *event);')
    out.append('int nnaudio_get_active_device_name(void *name);')
    out.append('int nnaudio_get_active_device_channel_count(void);')
    out.append('int nnaudio_list_device_name(void *name, int index);')
    out.append('float nnaudio_get_device_output_volume(const void *name);')
    out.append('void nnaudio_set_device_output_volume(const void *name, float volume);')
    out.append('int nnaudio_get_sample_byte_size(int format);')
    out.append('')
    out.append('/* The call of a function the runtime does not have a body for. */')
    out.append('void nn_stub_call(const char *name, void *a0, void *a1, void *a2, void *a3,')
    out.append('                  void *a4, void *a5, void *a6, void *a7);')
    out.append('')

    seen = set()
    for symbol, ns, meth in rows:
        if symbol in seen:
            continue
        seen.add(symbol)

        demangled = names.get(symbol, '')
        if not demangled or demangled == symbol:
            print('the symbol %s could not be read' % symbol, file=sys.stderr)
            continue
        name, ret, types = split_signature(demangled)
        arg_types = [ctype(t) for t in types]
        # the name of the method, which says which body it gets
        method = name.rsplit('::', 1)[-1]
        # The return type: what the demangler says, or the list of what the SDK's
        # functions give back.
        if ret != 'void':
            ret_type = ctype(ret)
        else:
            ret_type = RETURNS.get(method, 'void')

        # A float or double argument is passed in a vector register by the ABI, so it
        # has to be declared as such: a stub with uint64_t would read a register the
        # caller never wrote.
        def arg_decl(number, arg_type):
            if arg_type == 'float':
                return 'float a%d' % number
            if arg_type == 'double':
                return 'double a%d' % number
            return 'uint64_t a%d' % number

        arg_list = ', '.join(arg_decl(i, t) for i, t in enumerate(arg_types))
        full = arg_list

        out.append('%s %s(%s)' % (ret_type, symbol, full))
        out.append('{')
        # a float cannot be cast straight to a pointer, so it goes through an integer
        values = ['(void *)(uintptr_t)a%d' % i for i in range(len(arg_types))]
        while len(values) < 8:
            values.append('NULL')
        call = '    nn_stub_call("%s", %s);' % (
            name.replace('"', '\\"'), ', '.join(values))

        # a function with the same name but another number of arguments has its own
        # body, written as "the name/the number of arguments"
        body = REAL_BODIES.get('%s/%d' % (method, len(arg_types)))
        if body is None:
            body = REAL_BODIES.get(method)
        if body and ('a1' in body and len(arg_types) < 2):
            body = None
        # The pointers into the guest's own memory are translated: the guest's memory
        # sits at an offset from the address the guest expects, so the host cannot
        # use the pointer the guest gave as it is.
        if body:
            guest_args = GUEST_POINTERS.get('%s/%d' % (method, len(arg_types)))
            if guest_args is None:
                guest_args = GUEST_POINTERS.get(method, [])
            for n in guest_args:
                # (type *)aN  ->  (type *)guest_ptr(aN)
                body = body.replace('(void *)a%d' % n, '(void *)guest_ptr(a%d)' % n)
                body = body.replace('(const void *)a%d' % n,
                                    '(const void *)guest_ptr(a%d)' % n)
                body = body.replace('(const char *)a%d' % n,
                                    '(const char *)guest_ptr(a%d)' % n)
                body = body.replace('(int64_t *)a%d' % n,
                                    '(int64_t *)guest_ptr(a%d)' % n)
                body = body.replace('(uint64_t *)a%d' % n,
                                    '(uint64_t *)guest_ptr(a%d)' % n)
                body = body.replace('(uint32_t *)a%d' % n,
                                    '(uint32_t *)guest_ptr(a%d)' % n)
                body = body.replace('(const uint32_t *)a%d' % n,
                                    '(const uint32_t *)guest_ptr(a%d)' % n)
        if body and ret_type == 'void' and body.startswith('return '):
            # the function gives nothing back, so the result is dropped
            body = body[len('return '):].rstrip(';') + ';'
        if body and ret_type != 'void' and not body.startswith('return '):
            body = None
        if body and method in GUEST_POINTER_RESULTS:
            # the result is a pointer into the guest's memory: the guest has to see
            # its own address, not the host's
            body = body.replace('return ', 'return (void *)(uintptr_t)guest_addr(')
            if body.endswith(';'):
                body = body[:-1] + ');'
        if body:
            # the body gives the result itself, so there is no second return
            out.append('    %s' % body)
        else:
            out.append(call)
            if ret_type != 'void':
                out.append('    return (%s)0;' % ret_type)
        out.append('}')
        out.append('')

    # the symbols that are not C++: the body is the one that does nothing, and the
    # ones the runtime implements for real have their own
    for symbol in c_symbols:
        body = C_BODIES.get(symbol)
        out.append('uint64_t %s(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)' % symbol)
        out.append('{')
        if body:
            out.append('    %s' % body)
        else:
            out.append('    nn_stub_call("%s", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);' % symbol)
            out.append('    return 0;')
        out.append('}')
        out.append('')

    target = Path(options.out) if options.out else Path('runtime/nn/nn_stubs.c')
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text('\n'.join(out), encoding='utf-8')
    print('wrote %s (%d bytes)' % (target, len('\n'.join(out))), file=sys.stderr)


if __name__ == '__main__':
    import traceback
    try:
        main()
    except Exception:
        traceback.print_exc()
        raise
