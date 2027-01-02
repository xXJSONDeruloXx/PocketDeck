"""Connects Wine's memory and FEX's WoW64 module with the web CPU. It does nothing for programs without FEXWASM=1.
patch.py <untouched Madeira> <Madeira to change>: safe to run again."""
import pathlib
import shutil
import sys

FROM, ROOT = map(pathlib.Path, sys.argv[1:3])
HERE = pathlib.Path(__file__).resolve().parent.parent


changed = set()


def change(path, pairs):
    if path in changed:  # it would undo the first one
        raise SystemExit(f"{path}: changed in two places")
    changed.add(path)
    f = ROOT / path
    s = (FROM / path).read_text()
    for old, new in pairs:
        if s.count(old) != 1:
            raise SystemExit(f"{path}: found {s.count(old)} times: {old[:120]!r}")
        s = s.replace(old, new)
    if s != f.read_text():  # what did not change is not built again
        f.write_text(s)


# Direct3D maps its whole buffer for each draw call, and a 32-bit program gets a copy. Mostly nothing in it has changed since the last one,
# and writing it again would send it to the web each time.
change("wine/dlls/opengl32/unix_wgl.c", [
    ("static void *wow64_map_buffer( TEB *teb, struct buffer *buffer, GLenum target, GLuint name, GLintptr offset,\n",
     "static void copy_changes( char *to, const char *from, size_t length )\n{\n    size_t i, n;\n\n"
     "    for (i = 0; i < length; i += n)\n    {\n        n = length - i < 4096 ? length - i : 4096;\n"
     "        if (memcmp( to + i, from + i, n )) memcpy( to + i, from + i, n );\n    }\n}\n\n"
     "static void *wow64_map_buffer( TEB *teb, struct buffer *buffer, GLenum target, GLuint name, GLintptr offset,\n"),
    ("        memcpy( buffer->map_ptr, buffer->host_ptr, length );\n", "        copy_changes( buffer->map_ptr, buffer->host_ptr, length );\n"),
])

# Without the unlock only pages of signed files can run, and a jump to any other page that exists ends the app at once, without a signal. So Wine's way to run
# copies and to catch jumps to the originals is of no use there. The code of files that signed.py prepared is mapped from the signed library to where each file
# lies, as on other systems, and no other native code can run.
change("wine/include/wine/asm.h", [
    ("                       \"ldr x16, 1f\\n\\t\" \\\n                       \"ldr x16, [x16]\\n\\t\" \\\n",
     "                       \"adrp x16, \" __ASM_NAME(\"__wine_syscall_dispatcher\") \"\\n\\t\" \\\n"
     "                       \"ldr x16, [x16, :lo12:\" __ASM_NAME(\"__wine_syscall_dispatcher\") \"]\\n\\t\" \\\n"),
    ("                       \"ret\\n\" \\\n                       \"1:\\t.quad \" __ASM_NAME(\"__wine_syscall_dispatcher\") )\n",
     "                       \"ret\" )\n"),
])
# iOS does not keep x18. Read from the thread slot at once, a file needs few of the pieces that signed.py puts behind its code.
change("wine/include/winnt.h", [
    ("#elif (defined(__aarch64__) || defined(__arm64ec__)) && defined(__GNUC__)\nregister struct _TEB *__wine_current_teb __asm__(\"x18\");\n"
     "static FORCEINLINE struct _TEB * WINAPI NtCurrentTeb(void)\n{\n    return __wine_current_teb;\n}\n",
     "#elif (defined(__aarch64__) || defined(__arm64ec__)) && (defined(__GNUC__) || defined(__clang__))\n"
     "static FORCEINLINE struct _TEB * WINAPI NtCurrentTeb(void)\n{\n    struct _TEB *teb;\n"
     "    __asm__(\"mrs %0, tpidrro_el0\\n\\tand %0, %0, #~7\\n\\tldr %0, [%0, #0xff8]\" : \"=r\" (teb));\n    return teb;\n}\n"),
])
KEY = """/* The thread's block is in a slot of its own whose number is written in prepared code, see signed.py. */
static int fexwasm_key( pthread_key_t *key )
{
    pthread_key_t other[512];
    int i, n = 0, ret;

    while (!(ret = pthread_key_create( key, NULL )) && *key != 511 && n < 512) other[n++] = *key;
    if (ret && !pthread_key_delete( other[0] )) ret = pthread_key_create( key, NULL );
    for (i = 0; i < n; i++) if (other[i] != *key) pthread_key_delete( other[i] );
    if (*key != 511) dprintf( 2, "fexwasm: thread slot %d in place of 511\\n", (int)*key );
    return ret;
}

"""
change("build/ntdll-unix/loader_ios.c", [
    ("    os_log_error( OS_LOG_DEFAULT, \"[Wine ntdll] FATAL: %{public}s\", buf );\n",
     "    os_log_error( OS_LOG_DEFAULT, \"[Wine ntdll] FATAL: %{public}s\", buf );\n    dprintf( 2, \"fatal: %s\", buf );\n"),
    ("            pthread_key_create(&ios_teb_tls_key, NULL);\n", "            fexwasm_key(&ios_teb_tls_key);\n"),
    ("static void start_main_thread(void)\n{\n", KEY + "static void start_main_thread(void)\n{\n"),
    # A second program has its own data of ntdll. Where files run in place that is an image of its own, as Madeira already has it for programs of another kind.
    ("static int ios_load_child_ec_ntdll( PEB *child_peb, WORD machine )\n{\n",
     "extern int fexwasm_in_place_only(void);\nstatic SYSTEM_DLL_INIT_BLOCK *fexwasm_block_of_child;\n\n"
     "static int ios_load_child_ec_ntdll( PEB *child_peb, WORD machine )\n{\n"),
    ("    ios_set_proc_ntdll( child_peb, module, &funcs );\n    return 0;\n}\n",
     "    ios_set_proc_ntdll( child_peb, module, &funcs );\n"
     "    fexwasm_block_of_child = (void *)find_named_export( module, exports, \"LdrSystemDllInitBlock\" );\n    return 0;\n}\n"),
    ("        if (!is_machine_64bit( ios_cur_image_info()->Machine ))\n        {\n            CHILD_STAGE( \"load_wow64_ntdll\" );\n"
     "            load_wow64_ntdll( ios_cur_image_info()->Machine );\n",
     "        if (fexwasm_in_place_only())\n        {\n            CHILD_STAGE( \"load_own_ntdll\" );\n"
     "            if (ios_load_child_ec_ntdll( child_peb, ios_cur_image_info()->Machine == IMAGE_FILE_MACHINE_AMD64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_ARM64 ))\n"
     "                CHILD_BOOT_FAIL( \"its own ntdll did not load\\n\" );\n        }\n"
     "        if (!is_machine_64bit( ios_cur_image_info()->Machine ))\n        {\n            SYSTEM_DLL_INIT_BLOCK *shared = pLdrSystemDllInitBlock;\n"
     "            CHILD_STAGE( \"load_wow64_ntdll\" );\n"
     "            if (fexwasm_in_place_only() && fexwasm_block_of_child) pLdrSystemDllInitBlock = fexwasm_block_of_child;\n"
     "            load_wow64_ntdll( ios_cur_image_info()->Machine );\n"
     "            if (pLdrSystemDllInitBlock != shared)\n            {\n                *shared = *pLdrSystemDllInitBlock;  /* new threads start by it */\n"
     "                pLdrSystemDllInitBlock = shared;\n            }\n"),
    ("        if (is_arm64ec() != (ios_cur_image_info()->Machine == IMAGE_FILE_MACHINE_AMD64))\n        {\n            CHILD_STAGE( \"load_child_ec_ntdll\" );\n",
     "        if (fexwasm_in_place_only()) {}\n"
     "        else if (is_arm64ec() != (ios_cur_image_info()->Machine == IMAGE_FILE_MACHINE_AMD64))\n        {\n            CHILD_STAGE( \"load_child_ec_ntdll\" );\n"),
])

change("build/ntdll-unix/virtual_ios.c", [
    ("extern void *ios_jit_rx_base_global;  /* defined below */\n", """extern void *ios_jit_rx_base_global;  /* defined below */
extern void *ios_jit_rw_base_global;
static int fexwasm_plain(void) { return ios_jit_rx_base_global && ios_jit_rx_base_global == ios_jit_rw_base_global; }
int fexwasm_in_place_only(void) { return fexwasm_plain(); }

/* The libraries with the code of the prepared files, see signed.py. The mark tells which one a file belongs to. The system loads them, as the App Store
   encrypts what is in the files. */
extern uint32_t _dyld_image_count(void);
extern const char *_dyld_get_image_name( uint32_t );
extern const struct mach_header *_dyld_get_image_header( uint32_t );
static struct { const char *code; unsigned int mark; } fexwasm_libs[4];
static int fexwasm_lib_count;
/* Called by Windows.m before a program starts, so that the system never loads a library inside one of Wine's locks. */
void fexwasm_load_code(void)
{
    const char *path = getenv( "WINE_SIGNED_CODE" );
    char name[1024], file[1024], loaded[1024];
    unsigned int n;

    if (fexwasm_lib_count) return;
    for (; path && *path && fexwasm_lib_count < 4; path += strcspn( path, ":" ), path += *path == ':')
    {
        snprintf( name, sizeof name, "%.*s", (int)strcspn( path, ":" ), path );
        if (!realpath( name, file )) continue;
        if (!dlopen( file, RTLD_LAZY | RTLD_LOCAL ))
        {
            dprintf( 2, "fexwasm: %s not loaded: %s\\n", name, dlerror() );
            continue;
        }
        for (n = _dyld_image_count(); n--;)
        {
            const char *image = _dyld_get_image_name( n );

            if (!image || !realpath( image, loaded ) || strcmp( file, loaded )) continue;
            fexwasm_libs[fexwasm_lib_count].code = (const char *)_dyld_get_image_header( n );
            fexwasm_libs[fexwasm_lib_count].mark = *(const unsigned int *)(fexwasm_libs[fexwasm_lib_count].code + 0x3ffc);
            fexwasm_lib_count++;
            break;
        }
    }
    dprintf( 2, "fexwasm: %d libraries of signed code\\n", fexwasm_lib_count );
}
static const char *fexwasm_code( unsigned int mark )
{
    int i;

    for (i = 0; i < fexwasm_lib_count; i++) if (fexwasm_libs[i].mark == mark) return fexwasm_libs[i].code;
    return NULL;
}

/* Windows makes the code of a file that it moves writable for a while. Signed code has no addresses in it, and could never run again after that, so it stays
   as it is. mach: with vm_protect */
static int fexwasm_data_protect( mach_vm_address_t from, mach_vm_size_t size, int prot, int mach )
{
    mach_vm_address_t end = from + size;

    while (from < end)
    {
        mach_vm_address_t next = from, to = end;
        mach_vm_size_t length = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object = MACH_PORT_NULL;
        int ret, code = 0;

        if (!mach_vm_region( mach_task_self(), &next, &length, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &object ) && next <= from)
        {
            code = info.protection & VM_PROT_EXECUTE;
            if (next + length < end) to = next + length;
        }
        if (!code && (ret = mach ? (vm_protect)( mach_task_self(), from, to - from, FALSE, prot ) : (mprotect)( (void *)from, to - from, prot ))) return ret;
        from = to;
    }
    return 0;
}
/* iOS may allow other memory to be executable, and end the app when something runs there */
int fexwasm_mprotect( void *at, size_t size, int prot, int line )
{
    static int told;

    if (!fexwasm_plain()) return (mprotect)( at, size, prot );
    if (!(prot & PROT_EXEC)) return fexwasm_data_protect( (mach_vm_address_t)at, size, prot, 0 );
    if (told++ < 40) dprintf( 2, "fexwasm: %p+%lx stays without execution, line %d\\n", at, (unsigned long)size, line );
    errno = EACCES;
    return -1;
}
static kern_return_t fexwasm_vm_protect( mach_port_t task, vm_address_t at, vm_size_t size, boolean_t max, vm_prot_t prot, int line )
{
    if (max || !fexwasm_plain()) return (vm_protect)( task, at, size, max, prot );
    if (prot & VM_PROT_EXECUTE) return fexwasm_mprotect( (void *)at, size, PROT_EXEC, line ), KERN_PROTECTION_FAILURE;
    return fexwasm_data_protect( at, size, prot, 1 );
}
#define mprotect(at, size, prot) fexwasm_mprotect( (void *)(at), size, prot, __LINE__ )
#define vm_protect(task, at, size, max, prot) fexwasm_vm_protect( task, at, size, max, prot, __LINE__ )

"""),
    ("#ifdef WINE_IOS\n/* [wow-cpu-pool]: THE WOW64 CPU MODULE RUNS FROM ITS POOL COPY ONLY.\n", """#ifdef WINE_IOS
static struct file_view *find_view( const void *addr, size_t size );
/* The code of a file, where it lies. The lock is held. Code of 32-bit programs only runs translated. */
static int fexwasm_in_place( char *base, size_t size, int prot )
{
    struct file_view *view = find_view( base, 0 );
    const unsigned int *is;
    const char *code;
    char *text;
    vm_address_t to;
    vm_prot_t now, most;
    kern_return_t bad;
    mach_vm_address_t at;
    mach_vm_size_t length = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;

    if (!view || !(view->protect & SEC_IMAGE) || ios_wow_in_window( base )) return (mprotect)( base, size, prot & ~PROT_EXEC );
    is = (const unsigned int *)((const char *)view->base + 0x28);
    if (is[0] != 0x63734444 /* DDsc */ || !(code = fexwasm_code( is[4] )))
    {
        if (!ios_in_mach_exc) dprintf( 2, "fexwasm: no signed code for %p %s\\n", view->base, ios_pe_module_name( view->base, view->size ));
        return (mprotect)( base, size, prot & ~PROT_EXEC );
    }
    text = (char *)view->base + is[2];
    if (base >= text + is[3] || base + size <= text) return (mprotect)( base, size, prot & ~PROT_EXEC );
    at = (mach_vm_address_t)text;
    if (!mach_vm_region( mach_task_self(), &at, &length, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &object ) &&
        at <= (mach_vm_address_t)text && (info.protection & VM_PROT_EXECUTE)) return 0;
    to = (vm_address_t)text;
    bad = vm_remap( mach_task_self(), &to, is[3], 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), (vm_address_t)code + is[1], FALSE,
                    &now, &most, VM_INHERIT_COPY );
    if (bad || !(now & VM_PROT_EXECUTE))
    {
        dprintf( 2, "fexwasm: signed code %x+%x not mapped at %p, %d\\n", is[1], is[3], text, bad );
        return -1;
    }
    dprintf( 2, "fexwasm: signed code %x+%x at %p\\n", is[1], is[3], text );
    return 0;
}
/* A native file without signed code is refused, as Windows refuses one for another processor: the program goes on without it, where a jump into it would
   end the app without a word. */
static int fexwasm_refused( const char *base, const struct pe_image_info *info, const UNICODE_STRING *name )
{
    const unsigned int *is = (const unsigned int *)(base + 0x28);

    if (!fexwasm_plain() || !info->contains_code || (info->machine != IMAGE_FILE_MACHINE_ARM64 && !info->is_hybrid)) return 0;
    if (is[0] == 0x63734444 && fexwasm_code( is[4] )) return 0;
    dprintf( 2, "fexwasm: refused, it has no signed code: %s\\n", name ? debugstr_us( name ) : "?" );
    return 1;
}

/* [wow-cpu-pool]: THE WOW64 CPU MODULE RUNS FROM ITS POOL COPY ONLY.
"""),
    ("        if (!jit_rx_base || !jit_rw_base)\n        {\n            ERR(\"iOS JIT: no pool, cannot make",
     "        if (fexwasm_plain()) return fexwasm_in_place( base, size, unix_prot );\n"
     "        if (!jit_rx_base || !jit_rw_base)\n        {\n            ERR(\"iOS JIT: no pool, cannot make"),
    ("    status = map_image_into_view( view, nt_name, unix_fd, image_info, machine, shared_fd, needs_close );\n",
     "    status = map_image_into_view( view, nt_name, unix_fd, image_info, machine, shared_fd, needs_close );\n"
     "    if (!status && fexwasm_refused( view->base, image_info, nt_name )) status = STATUS_INVALID_IMAGE_FORMAT;\n"),
    # The end of a program.
    ("        dprintf( 2, \"[wow-window] slot %d B=%p released (owner peb=%p exited); torn down when the \"\n",
     "        fexwasm_end( (void *)base, 0 ),\n        dprintf( 2, \"[wow-window] slot %d B=%p released (owner peb=%p exited); torn down when the \"\n"),
    # For the thread that serves faults of all others. It must not wait long for the lock, whose owner may have faulted.
    ("NTSTATUS ios_virtual_handle_fault_for_thread( EXCEPTION_RECORD *rec, TEB *teb )\n{\n",
     "int fexwasm_serve( void *addr )\n{\n    char *page = ROUND_ADDR( addr, host_page_mask );\n    int i, ret = 0;\n\n"
     "    if (!fexwasm_fault) return 0;\n"
     "    for (i = 0; pthread_mutex_trylock( &virtual_mutex ); i++)\n    {\n        if (i == 200) return 0;\n        usleep( 20 );\n    }\n"
     "    ios_in_mach_exc = 1; /* no messages: what they read may fault, and then nobody serves it */\n"
     "    if (get_unix_prot( get_host_page_vprot( page )) & PROT_WRITE) ret = fexwasm_fault( page );\n"
     "    ios_in_mach_exc = 0;\n    pthread_mutex_unlock( &virtual_mutex );\n    return ret;\n}\n\n"
     "NTSTATUS ios_virtual_handle_fault_for_thread( EXCEPTION_RECORD *rec, TEB *teb )\n{\n"),
    # Views of the same section or file, see host.mm.
    ("                            fd, (long long)offset, (flags & MAP_SHARED) != 0, for_image );\n            return STATUS_SUCCESS;\n",
     "                            fd, (long long)offset, (flags & MAP_SHARED) != 0, for_image );\n"
     "            if (flags & MAP_SHARED)\n            {\n                struct stat shared;\n"
     "                if (!fstat( fd, &shared )) fexwasm_view( host_addr, host_size, shared.st_dev, shared.st_ino, offset );\n            }\n"
     "            return STATUS_SUCCESS;\n"),
    ("static void delete_view( struct file_view *view ) /* [in] View */\n{\n",
     "static void delete_view( struct file_view *view ) /* [in] View */\n{\n    fexwasm_unview( view->base, view->size );\n"),
    ("static void set_page_vprot( const void *addr, size_t size, BYTE vprot )\n{\n",
     "extern void fexwasm_view( void *addr, size_t size, unsigned long long device, unsigned long long file, long long offset );\n"
     "extern void fexwasm_unview( void *addr, size_t size );\n"
     "void (*fexwasm_access)( const void *addr, size_t size );\nint (*fexwasm_fault)( void *addr );\n"
     "static void set_page_vprot_raw( const void *addr, size_t size, BYTE vprot );\n"
     "static void set_page_vprot( const void *addr, size_t size, BYTE vprot )\n{\n"
     "    set_page_vprot_raw( addr, size, vprot );\n    if (fexwasm_access) fexwasm_access( addr, size );\n}\n"
     "static void set_page_vprot_raw( const void *addr, size_t size, BYTE vprot )\n{\n"),
    ("static void set_page_vprot_bits( const void *addr, size_t size, BYTE set, BYTE clear )\n{\n",
     "static void set_page_vprot_bits_raw( const void *addr, size_t size, BYTE set, BYTE clear );\n"
     "static void set_page_vprot_bits( const void *addr, size_t size, BYTE set, BYTE clear )\n{\n"
     "    set_page_vprot_bits_raw( addr, size, set, clear );\n    if (fexwasm_access) fexwasm_access( addr, size );\n}\n"
     "static void set_page_vprot_bits_raw( const void *addr, size_t size, BYTE set, BYTE clear )\n{\n"),
    ("    slot->owner         = pthread_self();\n    slot->teb_block     = NULL;\n",
     "    slot->owner         = pthread_self();\n    fexwasm_forget_blocks( base );\n    fexwasm_keep_top( base );\n    slot->teb_block     = NULL;\n"),
    ("            *p_teb_block = ptr;\n", "            *p_teb_block = ptr;\n            fexwasm_block( ptr );\n"),
    ("    teb_block_pos = 30;\n", "    teb_block_pos = 30;\n    fexwasm_block( teb_block );\n"),
    # The top of the web's memory holds what the web CPU itself needs (sync.h), so nothing of the program may be there.
    ("static struct ios_wow_window *ios_wow_slot_current(void)\n{\n",
     "extern void fexwasm_end( void *window, int reuse );\nstatic void fexwasm_forget_blocks( ULONG_PTR base );\n"
     "static int fexwasm_wanted(void)\n{\n    const char *on = getenv( \"FEXWASM\" );\n    return on && *on == '1';\n}\n"
     "static void fexwasm_keep_top( ULONG_PTR base )\n{\n    fexwasm_end( (void *)base, 1 );\n"
     "    if (fexwasm_wanted()) mmap_remove_reserved_area( (void *)(base + 0xf0000000ull), 0x10000000 );\n}\n"
     "static struct ios_wow_window *ios_wow_slot_current(void)\n{\n"),
    ("    if (laa && ios_wow_guard_inside()) return limit_4g - ios_wow_guard_size() - 1;\n",
     "    if (laa && fexwasm_wanted()) return 0xf0000000ull - 1;\n"
     "    if (laa && ios_wow_guard_inside()) return limit_4g - ios_wow_guard_size() - 1;\n"),
    # Every change of protection ends here, and gives write access back to pages that the web CPU watches.
    ('        ios_watch_after_protect( base, size, "mprotect" );\n    }\n#endif\n',
     '        ios_watch_after_protect( base, size, "mprotect" );\n    }\n#endif\n    if (fexwasm_access) fexwasm_access( base, size );\n'),
    ("static BOOL set_vprot( struct file_view *view, void *base, size_t size, BYTE vprot )\n{\n",
     "static void *fexwasm_blocks[64];\n"
     "static void fexwasm_block( void *block )\n{\n    int i;\n"
     "    for (i = 0; i < 64; i++) if (!fexwasm_blocks[i]) { fexwasm_blocks[i] = block; return; }\n}\n"
     "static void fexwasm_forget_blocks( ULONG_PTR base )\n{\n    int i;\n    fexwasm_unview( (void *)base, 0x100000000ull );\n"
     "    for (i = 0; i < 64; i++) if ((ULONG_PTR)fexwasm_blocks[i] - base < 0x100000000ull) fexwasm_blocks[i] = NULL;\n}\n"
     "/* 1: a thread's or the process's data, which the fault handler needs, or the clock, which is written elsewhere. 2: a signal stack, beside the first. */\n"
     "int fexwasm_kind( const void *page )\n{\n    SIZE_T block_size = signal_stack_mask + 1;\n    int i;\n"
     "    if (((ULONG_PTR)page & 0xffffffff) == 0x7ffe0000) return 1;\n"
     "    for (i = 0; i < 64; i++)\n"
     "        if (fexwasm_blocks[i] && (ULONG_PTR)page - (ULONG_PTR)fexwasm_blocks[i] < 32 * block_size)\n"
     "            return ((ULONG_PTR)page & signal_stack_mask) ? 2 : 1;\n"
     "    return 0;\n}\n"
     "int fexwasm_prot( const void *page )\n{\n    return get_unix_prot( get_host_page_vprot( page ) );\n}\n"
     "void fexwasm_protect( void *page, int watch )\n{\n    int prot = fexwasm_prot( page );\n"
     "    mprotect_exec( page, host_page_size, watch ? prot & ~PROT_WRITE : prot );\n}\n"
     "static __thread int fexwasm_depth;\nstatic __thread sigset_t fexwasm_signals;\n"
     "void fexwasm_lock( int take )\n{\n"
     "    if (take)\n    {\n        if (!fexwasm_depth++) server_enter_uninterrupted_section( &virtual_mutex, &fexwasm_signals );\n    }\n"
     "    else if (!--fexwasm_depth) server_leave_uninterrupted_section( &virtual_mutex, &fexwasm_signals );\n}\n"
     "static BOOL set_vprot( struct file_view *view, void *base, size_t size, BYTE vprot )\n{\n"),
    ("    if (!is_inside_signal_stack( stack ) && (vprot & VPROT_GUARD))\n    {\n        struct thread_stack_info stack_info;\n"
     "        if (!is_inside_thread_stack( page, &stack_info ))\n        {\n            set_page_vprot_bits( page, host_page_size, 0, VPROT_GUARD );\n",
     "    if (fexwasm_fault && err == EXCEPTION_WRITE_FAULT && (get_unix_prot( vprot ) & PROT_WRITE) && fexwasm_fault( page ))\n    {\n"
     "        mutex_unlock( &virtual_mutex );\n        rec->ExceptionCode = STATUS_SUCCESS;\n        return STATUS_SUCCESS;\n    }\n\n"
     "    if (!is_inside_signal_stack( stack ) && (vprot & VPROT_GUARD))\n    {\n        struct thread_stack_info stack_info;\n"
     "        if (!is_inside_thread_stack( page, &stack_info ))\n        {\n            set_page_vprot_bits( page, host_page_size, 0, VPROT_GUARD );\n"),
    # Zeroes a part of a page with the lock held, for which a fault there would wait.
    ("            if (!(prot & PROT_WRITE)) mprotect( host, host_page_size, PROT_READ | PROT_WRITE );\n",
     "            if (!(prot & PROT_WRITE)) mprotect( host, host_page_size, PROT_READ | PROT_WRITE );\n"
     "            else if (fexwasm_fault) fexwasm_fault( host );\n"),
    # Writes by the kernel do not fault, they fail, and are tried again after this.
    ("            return STATUS_INVALID_USER_BUFFER;\n    }\n    if (*has_write_watch)\n",
     "            return STATUS_INVALID_USER_BUFFER;\n        if (fexwasm_fault) fexwasm_fault( addr + i );\n    }\n    if (*has_write_watch)\n"),
    # One that fails half way has moved the file's position. What came out of a pipe or a socket is lost, so the memory is made ready for those before.
    ("ssize_t virtual_locked_read( int fd, void *addr, size_t size )\n{\n",
     "void fexwasm_ready( char *addr, size_t size )\n{\n    char *page = ROUND_ADDR( addr, host_page_mask ), *end = addr + size;\n\n"
     "    if (!fexwasm_fault) return;\n    fexwasm_lock( 1 );\n"
     "    for (; page < end; page += host_page_size) if (fexwasm_prot( page ) & PROT_WRITE) fexwasm_fault( page );\n    fexwasm_lock( 0 );\n}\n\n"
     "ssize_t virtual_locked_read( int fd, void *addr, size_t size )\n{\n    off_t position = lseek( fd, 0, SEEK_CUR );\n"),
    ("    ret = read( fd, addr, size );\n    if (ret != -1 || use_kernel_writewatch || errno != EFAULT) return ret;\n",
     "    if (position == -1) fexwasm_ready( addr, size );\n    ret = read( fd, addr, size );\n    if (ret != -1 || use_kernel_writewatch || errno != EFAULT) return ret;\n"
     "    if (position != -1) lseek( fd, position, SEEK_SET );\n"),
    ("    ret = recvmsg( fd, hdr, flags );\n    if (ret != -1 || use_kernel_writewatch || errno != EFAULT) return ret;\n",
     "    for (i = 0; i < hdr->msg_iovlen; i++) fexwasm_ready( hdr->msg_iov[i].iov_base, hdr->msg_iov[i].iov_len );\n"
     "    ret = recvmsg( fd, hdr, flags );\n    if (ret != -1 || use_kernel_writewatch || errno != EFAULT) return ret;\n"),
])

# The wineserver's answers come out of a pipe too, some of them straight into the program's memory.
change("build/ntdll-unix/server_ios.c", [
    ("static BOOL ios_read_reply_paged( uintptr_t dst, size_t size, BOOL *fault )\n{\n",
     "extern int (*fexwasm_fault)( void *addr );\nextern void fexwasm_ready( char *addr, size_t size );\n"
     "static BOOL ios_read_reply_paged( uintptr_t dst, size_t size, BOOL *fault )\n{\n"),
    ("        if (!read_reply_data( bounce, n )) return FALSE;\n",
     "        if (!read_reply_data( bounce, n )) return FALSE;\n        fexwasm_ready( (char *)dst, n );\n"),
    ("    while (size)\n    {\n        if ((ret = read( ntdll_get_thread_data()->reply_fd, (void *)dst, size )) > 0)\n",
     "    if (fexwasm_fault && !ios_reply_host_writable( dst, size )) fexwasm_ready( buffer, size );\n"
     "    while (size)\n    {\n        if ((ret = read( ntdll_get_thread_data()->reply_fd, (void *)dst, size )) > 0)\n"),
])

# Before the guard against endless faults counts it: a thread that fills the same buffer again and again faults there each time.
change("build/ntdll-unix/signal_arm64_ios.c", [
    ("#define IOS_STORE_SRC(r) ((r) == 31 ? 0ULL : state.__x[r])\n",
     "#define IOS_STORE_SRC(r) ((r) == 31 ? 0ULL : state.__x[r])\n"
     "extern int fexwasm_mprotect( void *at, size_t size, int prot, int line );\n"
     "#define mprotect(at, size, prot) fexwasm_mprotect( (void *)(at), size, prot, __LINE__ )\n"
     "int (*fexwasm_pause)(void);\n"),
    ("    if (is_inside_syscall( SP_sig(ucontext) ))\n    {\n        context.ContextFlags = CONTEXT_FULL | CONTEXT_EXCEPTION_REQUEST;\n        NtGetContextThread( GetCurrentThread(), &context );\n",
     "    if (fexwasm_pause && fexwasm_pause())\n    {\n        if (!is_inside_syscall( SP_sig(ucontext) )) ios_fixup_x18_for_return( ucontext );\n        return;\n    }\n"
     "    if (is_inside_syscall( SP_sig(ucontext) ))\n    {\n        context.ContextFlags = CONTEXT_FULL | CONTEXT_EXCEPTION_REQUEST;\n        NtGetContextThread( GetCurrentThread(), &context );\n"),
    ("            if (srcwatch_hit) handled = 1;\n",
     "            if (srcwatch_hit) handled = 1;\n"
     "            if (!handled && req->exception == EXC_BAD_ACCESS)\n            {\n"
     "                extern int fexwasm_serve( void *addr );\n                arm_exception_state64_t why;\n"
     "                mach_msg_type_number_t size = ARM_EXCEPTION_STATE64_COUNT;\n\n"
     "                if (!thread_get_state( thread, ARM_EXCEPTION_STATE64, (thread_state_t)&why, &size ) &&\n"
     "                    why.__esr >> 26 == 0x24 && (why.__esr & 0x40) && fexwasm_serve( (void *)fault_addr )) handled = 1;\n"
     "            }\n"),
    # Nothing here asks a debugger for anything
    ("        if (!mapped) {\n            ERR(\"page0: trying debugger", "        if (0) {\n            ERR(\"page0: trying debugger"),
    ("        dprintf(2, \"[brk-f00d] skipped stray StikDebug BRK at pc=%p (si_code=%d)\\n\",\n                (void *)PC_sig( context ), siginfo->si_code);\n", ""),
    ("                        : binsn == 0xd43e01a0 ? \"StikDebug-protocol(0xf00d)\" : \"other\");\n", "                        : \"other\");\n"),
    # A name in the log that Apple does not publish
    ('    if (strstr(sym, "__ulock_wait"))        return "ulock_wait(futex)";\n', '    if (strstr(sym, "ulock_wait"))          return "ulock_wait(futex)";\n'),
])

# Memory that the GPU may write to, and the commands that make it do so. What is write-combined goes to the GPU only.
change("dxmt/src/winemetal/unix/winemetal_unix.c", [
    ("static NTSTATUS\n_MTLDevice_newBuffer(void *obj) {", "extern void fexwasm_shared(void *address, size_t size, int on);\nstatic NTSTATUS\n_MTLDevice_newBuffer(void *obj) {"),
    ("static NTSTATUS\n_MTLCommandBuffer_commit(void *obj) {", "extern void fexwasm_written(void *resource);\nstatic NTSTATUS\n_MTLCommandBuffer_commit(void *obj) {"),
    ("  descriptor.visibilityResultBuffer = (id<MTLBuffer>)info->visibility_buffer;\n",
     "  descriptor.visibilityResultBuffer = (id<MTLBuffer>)info->visibility_buffer;\n  fexwasm_written((void *)info->visibility_buffer);\n"),
    ("      [encoder copyFromBuffer:(id<MTLBuffer>)body->src\n                 sourceOffset:body->src_offset\n                     toBuffer:",
     "      fexwasm_written((void *)body->dst);\n      [encoder copyFromBuffer:(id<MTLBuffer>)body->src\n                 sourceOffset:body->src_offset\n                     toBuffer:"),
    ("        break;\n      [encoder copyFromTexture:src\n                       sourceSlice:body->slice\n",
     "        break;\n      fexwasm_written((void *)body->dst);\n      [encoder copyFromTexture:src\n                       sourceSlice:body->slice\n"),
    ("      [encoder fillBuffer:(id<MTLBuffer>)body->buffer ", "      fexwasm_written((void *)body->buffer);\n      [encoder fillBuffer:(id<MTLBuffer>)body->buffer "),
    ("      wmt_stale_check(body->buffer, \"compute setBuffer\");\n", "      wmt_stale_check(body->buffer, \"compute setBuffer\");\n      fexwasm_written((void *)body->buffer);\n"),
    ("      wmt_stale_check(body->resource, \"compute useResource\");\n",
     "      wmt_stale_check(body->resource, \"compute useResource\");\n      if (body->usage & MTLResourceUsageWrite) fexwasm_written((void *)body->resource);\n"),
    ("      wmt_stale_check(body->resource, \"render useResource\");\n",
     "      wmt_stale_check(body->resource, \"render useResource\");\n      if (body->usage & MTLResourceUsageWrite) fexwasm_written((void *)body->resource);\n"),
    ("    buffer = [device newBufferWithBytesNoCopy:info->memory.ptr\n",
     "    const bool both = (info->options & 0xf) != WMTResourceOptionCPUCacheModeWriteCombined;\n"
     "    if (both) fexwasm_shared(info->memory.ptr, info->length, 1);\n"
     "    buffer = [device newBufferWithBytesNoCopy:info->memory.ptr\n"),
    ("                                  deallocator:NULL];\n  } else {\n    buffer = [device newBufferWithLength:info->length",
     "                                  deallocator:both ? ^(void *at, NSUInteger size) { fexwasm_shared(at, size, 0); } : NULL];\n"
     "  } else {\n    buffer = [device newBufferWithLength:info->length"),
    # An event that Direct3D 11 shares goes by a port, for which Metal has private calls. Both ends are in this process, so a port of our own stands for it.
    ("@protocol MTLDeviceSPI <MTLDevice>\n\n- (id<MTLSharedEvent>)newSharedEventWithMachPort:(mach_port_t)machPort;\n\n@end\n\n"
     "@interface MTLSharedEventHandle ()\n\n- (mach_port_t)eventPort;\n\n@end\n",
     "static NSMutableDictionary *shared_events;\nstatic pthread_mutex_t shared_events_lock = PTHREAD_MUTEX_INITIALIZER;\n"),
    ("  MTLSharedEventHandle *handle = [event newSharedEventHandle];\n  mach_port_t port = [handle eventPort];\n",
     "  mach_port_t port = MACH_PORT_NULL;\n"
     "  if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) return STATUS_UNSUCCESSFUL;\n"
     "  mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);\n"
     "  pthread_mutex_lock(&shared_events_lock);\n  if (!shared_events) shared_events = [[NSMutableDictionary alloc] init];\n"
     "  [shared_events setObject:event forKey:[NSNumber numberWithUnsignedInt:port]];\n  pthread_mutex_unlock(&shared_events_lock);\n"),
    ("  \n  // The eventPort method returns a send right that's owned by the handle.\n"
     "  // We need to add our own send right since we're keeping the port but releasing the handle.\n"
     "  // This increments the send right count so the port remains valid.\n"
     "  mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, 1);\n  \n  params->ret_mach_port = port;\n  [handle release];\n",
     "  params->ret_mach_port = port;\n"),
    ("  id<MTLDevice> device = (id<MTLDevice>)params->device;\n  id<MTLDeviceSPI> deviceSPI = (id<MTLDeviceSPI>)device;\n"
     "  params->ret_event = (obj_handle_t)metal_owned([deviceSPI newSharedEventWithMachPort:params->mach_port]);\n",
     "  pthread_mutex_lock(&shared_events_lock);\n"
     "  id<MTLSharedEvent> event = [[shared_events objectForKey:[NSNumber numberWithUnsignedInt:params->mach_port]] retain];\n"
     "  pthread_mutex_unlock(&shared_events_lock);\n"
     "  params->ret_event = (obj_handle_t)metal_owned(event);\n"),
])

W = "FEX/Source/Windows/WOW64/"
shutil.copytree(HERE, ROOT / W / "fexwasm", dirs_exist_ok=True, ignore=shutil.ignore_patterns("test", "*.md", "__pycache__"))
change(W + "CMakeLists.txt", [
    ("  target_link_options(wow64fex PRIVATE -static)\n", "  target_link_options(wow64fex PRIVATE -static -Wl,--section-alignment,65536)\n"),
    ("  IosMonoBridge.cpp\n", "  IosMonoBridge.cpp\n  fexwasm/emit.cpp\n  fexwasm/translate.cpp\n  fexwasm/code.cpp\n"),
    ('target_include_directories(wow64fex PRIVATE\n', 'target_include_directories(wow64fex PRIVATE\n  "${CMAKE_CURRENT_SOURCE_DIR}"\n'
     '  "${CMAKE_CURRENT_SOURCE_DIR}/fexwasm"\n  "${CMAKE_SOURCE_DIR}/FEXCore/Source"\n'),
])
forget = "  WebCpu::Forget(Address, Size);\n"
change(W + "Module.cpp", [
    ("  *Exception = FEX::Windows::HandleGuestException(Fault, *Exception, WowContext.Eip, WowContext.Eax, WowContext.Ecx);\n",
     "  *Exception = FEX::Windows::HandleGuestException(Fault, *Exception, WowContext.Eip, WowContext.Eax, WowContext.Ecx);\n"
     "  if (Exception->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && WowContext.Eip < 0x10000) { // a jump there: Core.cpp\n"
     "    Exception->NumberParameters = 2;\n    Exception->ExceptionInformation[0] = EXCEPTION_EXECUTE_FAULT;\n"
     "    Exception->ExceptionInformation[1] = WowContext.Eip;\n  }\n"),
    ("    FEXCore::DualMap::WriteOffset = static_cast<int64_t>(rw - rx);\n",
     "    FEXCore::DualMap::WriteOffset = static_cast<int64_t>(rw - rx);\n    FEXCore::Allocator::ios_fex_plain = rw == rx;\n"),
    ("void BTCpuProcessInit() {\n", '#include "Interface/Core/Pieces/pieces.h"\n#include "fexwasm/wine/WebCpu.inc"\n\nvoid BTCpuProcessInit() {\n'),
    ("  CTX->InitCore();\n  Context::HandlerConfig.emplace(*CTX);\n",
     '  if (const char* On = getenv("FEXPIECES"); On && (*On == \'1\' || *On == \'2\')) {\n    pieces::dump = *On == \'2\';\n    pieces::say = [](const char* Line) { IosRawReport("E [fexwasm] {}", Line); };\n'
     '    if (!pieces::start(false)) {\n      IOS_WOW64_REPORT_AND_DIE("[fexwasm] the pieces have no memory");\n    }\n'
     '    IosRawReport("E [fexwasm] guest code runs from pieces");\n  }\n  CTX->InitCore();\n  Context::HandlerConfig.emplace(*CTX);\n'),
    ("  if (BTCpuResetToConsistentStateImpl(Ptrs)) {\n",
     "  auto* const Host = Ptrs->ContextRecord;\n  const pieces::Machine Machine {reinterpret_cast<uint64_t*>(Host->X), reinterpret_cast<uint64_t*>(&Host->Sp), reinterpret_cast<uint64_t*>(&Host->Pc),\n                                 reinterpret_cast<uint32_t*>(&Host->Cpsr), Host->V};\n  if (pieces::active()) {\n    const uint64_t Pc = Host->Pc;\n    const bool Ours = pieces::toCode(Machine);\n    if (static std::atomic<uint64_t> Faults; pieces::say) {\n      if (const uint64_t N = ++Faults; N <= 8 || !(N & (N - 1))) {\n        IosRawReport(\"E [fexwasm] fault {}: code {:#x} at {:#x}, for FEX {:#x}, ours {}, word {:#x}\", N, static_cast<uint32_t>(Ptrs->ExceptionRecord->ExceptionCode), Pc, Host->Pc, Ours,\n                     pieces::contains(Host->Pc) ? *reinterpret_cast<const uint32_t*>(Host->Pc) : 0);\n      }\n    }\n  }\n"
     "  if (BTCpuResetToConsistentStateImpl(Ptrs)) {\n    if (pieces::active()) {\n      pieces::toPiece(Machine);\n"
     "    }\n"),
    ("  TLS.CachedCallRetSp() = TLS.ThreadState()->CurrentFrame->State.callret_sp;\n\n  Context::ScopedJITContextLock Lk {TLS};\n",
     "  TLS.CachedCallRetSp() = TLS.ThreadState()->CurrentFrame->State.callret_sp;\n\n  if (WebCpu::Active()) {\n    Context::LockJITContext(TLS);\n"
     "    WebCpu::Simulate(TLS, GetFrontendThreadData(TLS.ThreadState())->Web);\n  }\n  Context::ScopedJITContextLock Lk {TLS};\n"),
    ("void BTCpuFlushInstructionCache2(const void* Address, SIZE_T Size) {\n", "void BTCpuFlushInstructionCache2(const void* Address, SIZE_T Size) {\n" + forget),
    ("void BTCpuFlushInstructionCacheHeavy(const void* Address, SIZE_T Size) {\n", "void BTCpuFlushInstructionCacheHeavy(const void* Address, SIZE_T Size) {\n" + forget),
    ("void BTCpuNotifyMemoryProtect(void* Address, SIZE_T Size, ULONG NewProt, BOOL After, ULONG Status) {\n",
     "void BTCpuNotifyMemoryProtect(void* Address, SIZE_T Size, ULONG NewProt, BOOL After, ULONG Status) {\n" + forget),
    ("void BTCpuNotifyMemoryFree(void* Address, SIZE_T Size, ULONG FreeType, BOOL After, ULONG Status) {\n",
     "void BTCpuNotifyMemoryFree(void* Address, SIZE_T Size, ULONG FreeType, BOOL After, ULONG Status) {\n" + forget),
    ("void BTCpuNotifyUnmapViewOfSection(void* Address, BOOL After, ULONG Status) {\n",
     "void BTCpuNotifyUnmapViewOfSection(void* Address, BOOL After, ULONG Status) {\n  WebCpu::Forget(Address, 0);\n"),
    # A thread that was moved to other code while it waited: an odd address is that of a cell
    ("struct IosSyscallResume {\n", '#include "Interface/Core/Pieces/pieces.h"\nstruct IosSyscallResume {\n'),
    ("    return {DispatcherSP, ResumeAt};\n", "    return {DispatcherSP, pieces::active() ? pieces::cell(ResumeAt) + 1 : ResumeAt};\n"),
    ('      "mov x16, x1;"\n      "mov x1, #0;"\n      "br x16;"\n',
     '      "mov x16, x1;"\n      "mov x1, #0;"\n      "tbnz x16, #0, 2f;"\n      "br x16;"\n      "2:;"\n      "sub x29, x16, #1;"\n      "ldr x17, [x29];"\n      "br x17;"\n'),
    ("  uint32_t IosSyscallDepth {};\n};\n","  uint32_t IosSyscallDepth {};\n  struct WebCpuThread* Web {};\n};\n"),
    ("    std::this_thread::sleep_for(std::chrono::seconds(StartupSleep()));\n  }\n}\n",
     "    std::this_thread::sleep_for(std::chrono::seconds(StartupSleep()));\n  }\n  WebCpu::ProcessInit();\n}\n"),
    ("  delete GetFrontendThreadData(ThreadState);\n", "  WebCpu::ThreadTerm(GetFrontendThreadData(ThreadState)->Web);\n  delete GetFrontendThreadData(ThreadState);\n"),
    ("void BTCpuNotifyMemoryDirty(void* Address, SIZE_T Size) {\n", "void BTCpuNotifyMemoryDirty(void* Address, SIZE_T Size) {\n" + forget),
])

# The module for 64-bit programs, with pieces
A = "FEX/Source/Windows/ARM64EC/"
change(A + "CMakeLists.txt", [
    ("  target_link_options(arm64ecfex PRIVATE -static)\n", "  target_link_options(arm64ecfex PRIVATE -static -Wl,--section-alignment,65536)\n"),
    ('target_include_directories(arm64ecfex PRIVATE\n', 'target_include_directories(arm64ecfex PRIVATE\n  "${CMAKE_SOURCE_DIR}/FEXCore/Source"\n'),
])
# Wine resolves an import to the ARM code itself. Where files run in place that lies inside ntdll, and the table has nothing for it.
change(A + "Module.S", [
    ("  ldr w11, [x17, x16, lsl #2]\n  add x11, x11, x9\n", "  ldr w17, [x17, x16, lsl #2]\n  cbz w17, end\n  add x11, x17, x9\n"),
    # GetProcAddress gives the x64 stub of a function, the same bytes in every file: mov rax,rsp; mov [rax+32],rbx; push rbp; pop rbp; jmp <ARM code>
    ("end:\n  ret\n", "end:\n  ldr x16, [x11]\n  movz x17, #0x8b48\n  movk x17, #0x48c4, lsl #16\n  movk x17, #0x5889, lsl #32\n  movk x17, #0x5520, lsl #48\n"
     "  cmp x16, x17\n  b.ne 1f\n  ldursw x16, [x11, #10]\n  add x11, x11, x16\n  add x11, x11, #14\n  b \"CheckCall\"\n"
     # which may be a jump to another file: jmp [rip+n], and two zeros
     "1:\n  lsr x17, x16, #48\n  cbnz x17, 2f\n  movz x17, #0x25ff\n  cmp w17, w16, uxth\n  b.ne 2f\n  ldursw x16, [x11, #2]\n  add x11, x11, x16\n"
     "  ldur x11, [x11, #6]\n  b \"CheckCall\"\n2:\n  ret\n"),
])
change(A + "Module.cpp", [
    ('#include "Windows/Common/SHMStats.h"\n', '#include "Windows/Common/SHMStats.h"\n#include "Interface/Core/Pieces/pieces.h"\n'),
    ("  CTX->InitCore();\n  Exception::HandlerConfig.emplace(*CTX);\n",
     '  if (const char* On = getenv("FEXPIECES"); On && (*On == \'1\' || *On == \'2\')) {\n    pieces::dump = *On == \'2\';\n'
     '    pieces::say = [](const char* Line) { LogMan::Msg::EFmt("[fexwasm] {}", Line); };\n'
     '    IosEcReturnWithRet = 0;     // a return comes in by the dispatcher\n    IosCallRetStackElided = 1;  // its register is one of pieces.cpp\n'
     '    if (!pieces::start(true)) {\n      LogMan::Msg::EFmt("[fexwasm] the pieces have no memory");\n      return STATUS_NO_MEMORY;\n    }\n'
     '    LogMan::Msg::EFmt("[fexwasm] guest code runs from pieces");\n  }\n  CTX->InitCore();\n  Exception::HandlerConfig.emplace(*CTX);\n'),
    ("  Args->Rec = FEX::Windows::HandleGuestException(Fault, Rec, Args->Context.Pc, Args->Context.X8, Args->Context.X0);\n",
     "  Args->Rec = FEX::Windows::HandleGuestException(Fault, Rec, Args->Context.Pc, Args->Context.X8, Args->Context.X0);\n"
     "  if (Args->Rec.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && Args->Context.Pc < 0x10000) { // a jump there: Core.cpp\n"
     "    Args->Rec.NumberParameters = 2;\n    Args->Rec.ExceptionInformation[0] = EXCEPTION_EXECUTE_FAULT;\n"
     "    Args->Rec.ExceptionInformation[1] = Args->Context.Pc;\n  }\n"),
    # ReservedForPerf of the TEB, which nothing else uses: by it Wine tells a trap of the program's from one of native code (signal_arm64_ios.c in wine/changes.py)
    ("  CPUArea.DispatcherLoopTopEnterEC() = EnterEC;\n", "  CPUArea.DispatcherLoopTopEnterEC() = pieces::enterEc(0, EnterEC);\n"
     "  if (pieces::active()) {\n    *reinterpret_cast<const uint64_t**>(reinterpret_cast<uintptr_t>(IOSLoadTEB()) + 0x1750) = pieces::range();\n  }\n"),
    ("  CPUArea.DispatcherLoopTopEnterECFillSRA() = EnterECFillSRA;\n", "  CPUArea.DispatcherLoopTopEnterECFillSRA() = pieces::enterEc(1, EnterECFillSRA);\n"),
    ("    Cont = ResetToConsistentStateImpl(CPUArea, Exception, GuestContext, NativeContext);\n",
     "    const pieces::Machine Machine {reinterpret_cast<uint64_t*>(NativeContext->X), reinterpret_cast<uint64_t*>(&NativeContext->Sp),\n"
     "                                   reinterpret_cast<uint64_t*>(&NativeContext->Pc), reinterpret_cast<uint32_t*>(&NativeContext->Cpsr), NativeContext->V};\n"
     "    if (pieces::active()) {\n      pieces::toCode(Machine);\n    }\n"
     "    Cont = ResetToConsistentStateImpl(CPUArea, Exception, GuestContext, NativeContext);\n"
     "    if (Cont && pieces::active()) {\n      pieces::toPiece(Machine);\n    }\n"),
    ("          __builtin___clear_cache(reinterpret_cast<char*>(SmcPc), reinterpret_cast<char*>(SmcPc) + 4);\n",
     "          if (pieces::active()) {\n            pieces::changed(reinterpret_cast<void*>(SmcPc), 4);\n          } else {\n"
     "            __builtin___clear_cache(reinterpret_cast<char*>(SmcPc), reinterpret_cast<char*>(SmcPc) + 4);\n          }\n"),
])

# A program that jumps to a low address gets its access violation from FEX's own code for that. FEX would jump to address 0 itself: that ends the app without
# the unlock, and in a 64-bit program it looks like native code that did it.
change("FEX/FEXCore/Source/Interface/Core/Core.cpp", [
    ("    LogMan::Msg::IFmt(\"[iOS] CompileBlock: REFUSING low/invalid RIP={:#x}\", GuestRIP);\n    return 0;\n",
     "    LogMan::Msg::IFmt(\"[iOS] CompileBlock: REFUSING low/invalid RIP={:#x}\", GuestRIP);\n"
     "    Frame->State.rip = GuestRIP;\n    return Frame->Pointers.GuestSignal_SIGSEGV;\n"),
])
change("FEX/FEXCore/Source/Interface/Core/JIT/JIT.cpp", [
    ("      HostCode = static_cast<Context::ContextImpl*>(Thread->CTX)->CompileBlock(Frame, GuestRip, 0);\n",
     "      HostCode = static_cast<Context::ContextImpl*>(Thread->CTX)->CompileBlock(Frame, GuestRip, 0);\n"
     "      if (HostCode == Frame->Pointers.GuestSignal_SIGSEGV) return HostCode; // not to be linked: it takes the address from the state\n"),
])

# An MMX register's upper half is not always clear: movdq2q and pmaddwd leave something there.
change("FEX/FEXCore/Source/Interface/Core/OpcodeDispatcher/Vector.cpp", [
    ("  if (ToXMM) {\n    Src = VZeroExtendOperand(OpSize::i128Bit, Op->Src[0], Src);\n",
     "  if (ToXMM) {\n    Src = _VMov(OpSize::i64Bit, Src);\n"),
])

# A thread that never emitted code has no guard page, and its address 0 would match a jump to nowhere.
change("FEX/Source/Windows/Common/JITGuardPage.h", [
    ("  if (Address >= reinterpret_cast<void*>(Thread->JITGuardPage) &&", "  if (Thread->JITGuardPage && Address >= reinterpret_cast<void*>(Thread->JITGuardPage) &&"),
])

# FEX makes its dispatcher when it starts, also when the web runs the program. It is never entered then, so it may be ordinary memory.
change("FEX/FEXCore/include/FEXCore/Utils/AllocatorHooks.h", [
    ("inline void* VirtualAlloc(void* Base, size_t Size, bool Execute = false, bool Commit = true) {\n  // Allocate top-down",
     "inline void* VirtualAlloc(void* Base, size_t Size, bool Execute = false, bool Commit = true) {\n#if defined(FEX_IOS_HOST) && !defined(ARCHITECTURE_arm64ec)\n"
     "  if (ios_fex_plain) Execute = false;\n#endif\n  // Allocate top-down"),
    ("extern uintptr_t ios_fex_jit_pool_rx;\n", "extern uintptr_t ios_fex_jit_pool_rx;\ninline bool ios_fex_plain;\n"),
])

# What Apple does not publish and an app in its store may not name. public.m replaces the functions; these are Objective-C, which has no such way.
# Madeira's settings for a pointer on an iPhone are both off here.
f = ROOT / "app/Madeira/PhonePointer.m"
s = "void madeira_phone_pointer_setup(void) {}\nconst char *madeira_phone_pointer_status(void) { return \"not used\"; }\n"
if f.read_text() != s:
    f.write_text(s)

# Windows.m of the app
def app():
    f = pathlib.Path("/ours/Windows.m")
    t = pathlib.Path("/tools/Windows.m").read_text()
    for old, new in [
        ("    if (!run) {\n        size = NSProcessInfo", "    bool (*is_signed)(void) = dlsym(RTLD_DEFAULT, \"shell_signed\");\n"
         "    if (!run && is_signed && is_signed()) {  // no code but signed files, see fexwasm/wine/signed.py\n"
         "        size = GB / 4;\n"
         "        run = writable = mmap(START, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);\n"
         "        if (run == MAP_FAILED) run = writable = NULL;\n        setenv(\"FEXWASM\", \"1\", 1);\n"
         "        setenv(\"WINE_D3D_CONFIG\", \"csmt=0\", 0);  // a second thread for OpenGL costs more crossings than it saves\n"
         "        setenv(\"MADEIRA_NO_PLAIN_EXEC\", \"1\", 1);  // iOS grants it, and ends the app when such code runs\n    }\n"
         "    if (!run) {\n        size = NSProcessInfo"),
        ("static void code_pool_empty(void) {\n", "static void code_pool_empty(void) {\n"
         "    if (run == writable) { mmap(run, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0); return; }\n"),
        ("    setenv(\"MADEIRA_EXE\", program, 1);\n", "    setenv(\"MADEIRA_EXE\", program, 1);\n"
         "    setenv(\"WINE_SIGNED_CODE\", [NSString stringWithFormat:@\"%@/aarch64-windows/code.dylib:%@/aarch64-windows/proton.dylib:%@/arm64ec-windows/code.dylib:%@/prepared/lib/wine/vkd3d-proton/aarch64-windows/code.dylib\", folder, folder, folder, folder].fileSystemRepresentation, 1);\n"
         "    extern void fexwasm_load_code(void);\n    fexwasm_load_code();\n"),
    ]:
        if t.count(old) != 1:
            raise SystemExit(f"Windows.m: found {t.count(old)} times: {old!r}")
        t = t.replace(old, new)
    if t != f.read_text():
        f.write_text(t)
app()

# A source of Wine's that an earlier version of this file changed has a copy in the upper layer, which would hide all later changes to it
OVER = pathlib.Path("/upper/work/up/Madeira")
for f in [*OVER.glob("wine/dlls/**/*.[ch]"), *OVER.glob("build/ntdll-unix/*.[ch]")]:
    path = f.relative_to(OVER).as_posix()
    if path not in changed and (FROM / path).is_file() and (FROM / path).read_bytes() != (ROOT / path).read_bytes():
        shutil.copyfile(FROM / path, ROOT / path)
        print(f"{path}: as it is in the other build again")
