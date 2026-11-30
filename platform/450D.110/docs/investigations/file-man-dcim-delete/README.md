# 450D file_man DCIM delete: stale Canon catalog and Err 99

Status: **root cause identified; the 450D-gated fix is implemented and
hardware-verified for JPG-only, CR2-only and whole-shot deletes.**

Scope: `modules/file_man` deletes a JPEG in `DCIM/100CANON` with
`FIO_RemoveFile()`.  The file disappears from the filesystem, but Canon's
`FM`/`FC` catalog still lists it.  Playback then shows the deleted image,
fails to decode it, and a second trash press on that stale entry ends in
`Err 99`.

This investigation records the log evidence, the code paths involved, the
proposed guardrail (protect `DCIM/<digits>CANON`), and the deeper
Canon-catalog integration option.

---

## 1. Symptom

Reported sequence:

1. Delete an image from `DCIM/100CANON/` with the ML File Manager.
2. Enter Playback.  The image is still in the list and shows an error when
   selected; the display does not move on cleanly.
3. Press trash again to delete that image.  The camera hard-crashes with
   `Err 99`.

This is not a fault in `FIO_RemoveFile()` itself.  The filesystem delete
succeeds.  The crash happens later, in Canon's erase path, because Canon's
in-memory file catalog still contains the entry.

---

## 2. Log evidence

Log: `/tmp/malware/450d/log000.log`, final boot.

### 2.1 The first erase works

```text
5331:  8413.045 [FM] FM_RemoveFile (0x91925ae0)
5333:  8415.513 [FM] fmRemoveFile (0x91925ae0)
5343:  8438.561 [FC] _FC_RemoveFileWithFreeCluster : (byFileType = 0x0)
5344:  8440.029 [RSC] RemoveFileCacheItem (0x91925ae0)
5350:  8459.682 [GUI] GUI_GetTotalFileInDrive FM_GetDriveObject Num(6)
```

The erased object is `IMG_9646.JPG`; the file count falls 7 -> 6.  Canon's
`FM`/`FC` path runs and updates the catalog, so this erase is consistent.

### 2.2 The next image only has a cached thumbnail

```text
5353:  8460.194 [FC] _FC_GetFileObject (2, 100, 9645, 0)
5355:  8467.382 [CFS] Mini Info. (0x1000000e)
5356:  8467.523 [SBF]OpenFileCache ID = EC670
5359:  8467.843 [FM] fmGetThumbnailInfo
5391:  8493.037 [GUI] OneDrawImageWithoutThumbnail DrawOneImage(13)
5392:  8493.088 [GUI] SetPlErrorCode(13)
```

`IMG_9645.JPG` is the file that was already removed behind Canon's back.
Its catalog entry and thumbnail cache survive, which is why the image still
"exists" in the Playback list.  The full JPEG is gone, so the real draw fails
with Canon playback error 13.

### 2.3 Trash on the stale entry crashes

```text
5630: 14969.636 [FM] fmRemoveFile (0x91925ad0)
5639: 14974.865 [FM] fmRemoveFile : NumberNotify (9647 -> 9647)
5641: 14982.289 [FC ERROR] FIO_GetFileSize (B:/DCIM/100CANON/IMG_9645.JPG) failed
5642: 14982.472 [FC ERROR] _FC_RemoveFileWithFreeCluster (err = 0x1000000e)
5643: 14982.833 [MC] gmErrorRequestChangeCBR (0x82114001)
5644: 14982.945 [MC] gmErrorRequestChangeCBR : ErrorSend (110, ABORT)
...
5754: 15250.444 [GUI] MainEventHandler PROP_ERROR_FOR_DISPLAY(2)
5819: 15328.341 [GUI] StartErrForCameraApp
```

The erase path asks CFS for the size of `IMG_9645.JPG`, which is already
gone.  `_FC_RemoveFileWithFreeCluster` aborts with `0x1000000e`, Canon raises
external error 2, and the camera displays `Err 99`.

`0x1000000e` is the same "file not found" signature seen in the earlier
`timelapse_video` stale-stills case.  It is not a decode error; it is the
lookup failing before the erase can start.

### 2.4 IMG_9645.JPG did exist earlier

```text
2591: 47402.573 [RSC] IssueDcfNo : 9645, 100
2970: 59307.037 [FW] B:/DCIM/100CANON/IMG_9645.JPG write done (4798KB/S)
```

The file was written successfully in an earlier session.  In the final boot
it is absent from CFS but still present in Canon's catalog.  The raw
`FIO_RemoveFile()` call leaves no `[FM]` trace, which is why the first
deletion of 9645 is not visible in the log.

---

## 3. Mechanism

Canon keeps three related layers:

```text
GUI / Playback list
        |
        v
FM (file manager) -> FC catalog (directory/file objects, thumbnails)
        |
        v
CFS / FIO -> FAT filesystem
```

`FIO_RemoveFile()` in `src/fio-ml.c` only reaches the bottom layer:

```c
int _FIO_RemoveFile(const char * filename);
int FIO_RemoveFile(const char * filename)
{
    char new_filename[FIO_MAX_PATH_LENGTH];
    fixup_filename(new_filename, filename, sizeof(new_filename));
    return _FIO_RemoveFile(new_filename);
}
```

It does not call Canon's `FM_RemoveFile()` / `fmRemoveFile()`, does not
update the `FC` object table, and does not free the `RSC` file-cache item.
The Playback list therefore keeps a stale entry.  The cached thumbnail can
still be drawn, but the full decode and the later erase fail.

Mode changes and re-entering Playback do not rebuild that catalog.  Only a
card reinsert, power-cycle, or format reliably does (as observed in the
earlier `timelapse_video` investigation).

---

## 4. Where file_man triggers it

`modules/file_man/file_man.c`:

- `delete_file()` at line 773; deletes with:
  ```c
  FIO_RemoveFile(mf->name);          /* line 796 */
  ```
  The return value is ignored, and only ML's own menu is refreshed with
  `BrowseUp()`.
- `FileMove()` at line 503; uses `FIO_MoveFile()` at line 528.  On this port
  `FIO_MoveFile()` is copy + `FIO_RemoveFile()`, so moving a file out of
  `DCIM` has the same stale-catalog effect.
- `file_menu()` at line 1047 adds the `Delete` action; the `Move` action is
  added in the same block.
- No RAW/JPG companion handling exists.  Deleting only one half of a
  RAW+JPEG pair can leave a second stale or orphaned catalog entry.

Other modules that call `FIO_RemoveFile()` on DCIM files are exposed to the
same failure.  `tl_video`'s "Delete stills" already had this signature; the
guardrail described below should be shared or copied there.

---

## 5. Proposed fix: protect `DCIM/<digits>CANON`

This is a targeted guardrail.  It prevents `file_man` from creating stale
Playback entries while keeping the module useful for `ML/`, `ML/LOGS/`,
timelapse folders, and non-DCIM cleanup.

### 5.1 Path rule

Match the whole DCF-folder class, not just `100CANON`:

```text
[A-Z]:/DCIM/<one or more digits>CANON/...
```

- Case-insensitive: FAT accepts `dcim/100canon`.
- Any drive letter: `A:` or `B:`.
- Folder rollover matters: `100CANON`, `101CANON`, and later folders.
- Do not use `sscanf("%dCANON")`; it accepts signs and spaces.  Check digits
  manually.

A helper along these lines is enough:

```c
/* 1 if path is [drive:]/DCIM/<digits>CANON[/...] */
static int path_is_dcim_dcf(const char *path);
```

### 5.2 Operations to restrict

Recommended variant:

- **Delete**: refuse any path in a DCF folder.
- **Move**: refuse when the *source* is in a DCF folder.  `FIO_MoveFile()`
  deletes the source and would create the same stale entry.
- **Copy into DCF**: refuse when the *destination* is in a DCF folder, to
  avoid overwriting a cataloged file behind Canon's cache.
- **Copy out of DCF**: allow.  Reading an image to back it up is safe.
- **Browse / view / preview**: allow.

Strict variant (matches "never modify DCIM from file_man"):

- Refuse Delete and Copy whenever the current path is inside a DCF folder.
- Simpler to explain, but it removes the ability to copy files out of the
  camera.

In both variants, skip the individual file with a beep and a status message
such as:

```text
Protected DCF folder: use Canon Playback erase
```

Do not silently filter entries; the user must see why nothing happened.

### 5.3 Code points

- `delete_file()` line 773: check each `mf->name` before the
  `FIO_RemoveFile()` at line 796.
- `FileMove()` line 503: check `mf->name` before `FIO_MoveFile()` at line
  528, and `dstfile` if move-into-DCIM should also be blocked.
- `FileCopy()` line 467: check `dstfile` before `FIO_CopyFile()` at line
  491.
- `file_menu()` line 1047: optionally keep the action visible and let the
  worker refuse it, or hide it while the current directory is a DCF folder.

Keep the existing `AUTOEXEC.BIN` protection.

### 5.4 What this does not fix

- It does not repair a card that already has a stale catalog entry.  Reboot
  or reinsert the card after reproducing.
- It does not change Canon's catalog behavior.  Other modules that delete
  DCIM files need the same rule.
- It does not make `FIO_RemoveFile()` safe for DCF files in general; it only
  keeps this module away from that operation.

---

## 6. Deeper option: integrate with Canon FM/FC

A complete fix would delete through Canon's own file-manager path or update
the catalog afterwards.

Candidate ROM facilities (the stock 450D `.sym` exported none of these;
addresses below are from `ROM1.BIN` and still need verification before use;
`FC_ReScanFile` is now stubbed for the test build in section 6A):

- `FM_RemoveFile` and `fmRemoveFile`: catalog-aware delete, but they take an
  FC object handle, not a path.
- `_FC_GetFileObject` / `_FC_GetFileObjectHandleList` /
  `ctgFileGetLastFileHandle` / `ctgFileGetNextFileHandle`: obtain a handle
  for a drive/dir/file number.
- `_FC_RemoveFileWithFreeCluster`: lower-level remove used by
  `fmRemoveFile`.
- `FC_ReScanFile` / `_FC_ReScanFile`: rescan one file after an external
  change; could drop a deleted entry from the catalog.
- `FC_CloseCatalog` / `FC_OpenCatalog` (`_FC_OpenCatalog` runs
  `ctgFileScan`): rebuild the catalog for a drive.

Two possible designs:

1. **Delete through FM**: parse drive/dir/file number from the path, get the
   FC object handle, call `FM_RemoveFile(handle)`.  The filesystem and catalog
   stay in sync.  Needs the right Canon idle/UI-lock context; this is the
   path the Canon erase dialog uses.
2. **Delete with FIO, then rescan**: `FIO_RemoveFile()`, then call
   `FC_ReScanFile` for the entry or close/reopen the catalog.  Simpler in
   file_man, but the rescan must run while Canon is idle and its catalog is
   not in use.

Risks:

- These are unexported internals.  A wrong signature or context can deadlock
  the GUI/card tasks or corrupt the catalog.
- The catalog is shared with Playback, image display, and file creation.
  Closing/reopening it under a live UI is not obviously safe.
- The earlier `timelapse_video` work found that changing GUI/playback mode
  does **not** refresh the catalog, so a mode-change workaround is not
  sufficient.

This option should only be attempted with a dedicated test build and a card
that can be reinserted/power-cycled freely.

---

## 6A. Implemented test: FIO delete + `FC_ReScanFile`

The first test build follows the second design above.

### 6A.1 ROM entry point

`ROM1.BIN` contains the public wrapper at `0xFFBB5738`:

```text
FC_ReScanFile(path)
    lock FC catalog
    _FC_ReScanFile(path)        at 0xFFBBDC9C
    unlock FC catalog
    return internal result
```

The wrapper's literal pool at `0xFFBB57A0` contains the strings
`[FC] FC_ReScanFile` and
`[FC ERROR] FC_ReScanFile : _FC_LockCatalog [%#x]`.
The internal function parses the path into drive/dir/file, scans the
containing directory with `FIO_FindFirstEx`/`FIO_FindNextEx`, and updates the
FC catalog/counts.  The return value is 0 on success.

This symbol is not in the stock 450D `.sym`.  It is added in
`platform/450D.110/stubs.S`:

```asm
NSTUB(0xFFBB5738, FC_ReScanFile)
```

### 6A.2 file_man changes

- `modules/file_man/file_man.h`: declares `FC_ReScanFile(const char *path)`
  under `CONFIG_450D`.
- `modules/file_man/Makefile`: adds `-DCONFIG_450D` for the module build.
- `file_man.c`:
  - `path_is_dcim_dcf()` matches `[drive:]/DCIM/<digits>CANON/...`;
  - `fileman_parse_dcf()` extracts drive/dir/file from the path;
  - `fileman_make_handle()` builds the packed FC handle;
  - `fileman_rescan_handle()` tries handle types 1-3 and logs every result
    with `FILEMAN_TRACE()` (ML_TRACE plus DryosDebugMsg class 50);
  - `fileman_rescan_dcf()` calls the handle helper after a delete/move;
  - `delete_file()` calls it after a successful `FIO_RemoveFile()`;
  - `FileMove()` calls it on the source after a successful `FIO_MoveFile()`;
  - a `"FC rescan test"` File Manager action runs the handle test on the
    current file without deleting it;
  - `fileman_path_blocked()` implements the DCIM guard, initially disabled.
- `modules/file_man/Makefile` also defines `CONFIG_DEBUG_INTERCEPT` so
  `ML_TRACE()` is active in the module.

If the rescan returns nonzero, `file_man` enables the DCIM guard for the rest
of the session and shows:

```text
Card index update failed (<rc>); reboot before Playback
```

That prevents a second stale DCIM delete from being made before the card is
rebooted or reinserted.

### 6A.3 Test build

Bundle: `work/dist/fileman-rescan-test/`

```text
autoexec.bin
ML/modules/450D_110.sym
ML/modules/file_man.mo
```

The bundle also contains `README.txt` with the install and test steps.

The fallback guardrail can be built directly without waiting for a rescan
failure:

```sh
make -C modules/file_man clean
make -C modules/file_man FILEMAN_DCIM_GUARD=1
```

### 6A.4 What to verify

1. The log contains `[FILEMAN] FC_ReScanFile(handle=...) type=1 = 0` for an
   existing JPG after `"FC rescan test"`.
2. The deleted image is gone from the Playback list without a reboot.
3. Canon Playback erase of the remaining images still works (no `Err 99`).
4. `FC_ReScanFile()` does not hang the GUI or the card task.
5. The `RSC` thumbnail cache does not keep the deleted entry visible.

If the rescan does not remove the catalog entry, the hardware result should be
recorded here and the DCIM guard should be enabled by default.

### 6A.5 First hardware result: 0x82110007, and the handle layout

The first test build returned:

```text
Card index update failed (-2112815097)
```

`-2112815097` is `0x82110007`.  The trace showed:

```text
[FC] FC_ReScanFile
[FC] _FC_LockCatalog (0)
[FC ERROR] FC_ReScanFile : _FC_LockCatalog [0x82110007]
```

The lock parsed drive **0**, not drive 2.  `FC_ReScanFile()` therefore does
not take a path string; it takes the packed Canon file handle used by the FC
catalog.  ROM helper `0xFFD178D8` is a bitfield extractor:

```text
bits 30-31  drive        (B: = 2)
bits 28-29  file type    (JPG = 1)
bits 18-27  directory    (100CANON -> 100)
bits 4-17   file number  (IMG_9645 -> 9645)
bits 0-3    flags
```

For example:

```text
B:/DCIM/100CANON/IMG_9645.JPG -> 0x91925AD0
```

which matches the handles Canon used in the original `log000.log`
(`0x91925ad0` for IMG_9645, `0x91925ae0` for IMG_9646).

The diagnostic build now:

- parses drive/dir/file from the DCF path;
- builds the handle and tries file types 1, 2 and 3;
- logs every attempt:
  ```text
  [FILEMAN] FC_ReScanFile(handle=0x91925ad0 type=1) = <rc> (0x<hex>)
  ```
- offers `"FC rescan test"` to run this on an existing file without deleting
  it.

The next question is whether handle type 1 returns 0 after the file has been
deleted, and whether that removes the Playback entry.  If it does, this is the
production fix.  If it returns 0 but leaves the entry, or fails because the
file is gone, the DCIM guardrail is the fallback.

### 6A.6 Second hardware result: rescan returns 0 but re-adds the file

Handle type 1 returned 0 after the delete, but the trace showed the file
being put back into the catalog:

```text
[FC] FC_ReScanFile
[FC] _FC_LockCatalog (2)
[FC] _FC_ReScanFile (2, 100, 9650, 0)
[FC] ctgFileDelete (DCF = 9650) in 100CANON
[FC] FSUopenDir (B:/DCIM/100CANON)
...
[FC] ctgFileAdd (DCF = 9650)
[FC] ctgFileSet (IMG_9650.JPG, attrib = 0x20, type = 0x4, 0x0)
[FC] _FC_ReScanFile set(IMG_9650.JPG)
[FILEMAN] FC_ReScanFile(handle=0x91925b20 type=1) = 0 (0x0)
```

The rescan removes the catalog entry, reopens the directory, still sees the
deleted file in the `FSU` directory read, and re-adds it.  This is a
directory-cache race between `FIO_RemoveFile()` and the `FSU` scan; a 0 return
does not mean the entry is gone.  `FC_ReScanFile` is therefore not usable for
deletion.

### 6A.7 Next test: direct FC removal by handle

The next build tests the FC removal paths directly, without a directory
rescan:

- `FC_RemoveFile(handle)` at `0xFFBB50A0`, wrapper around `_FC_RemoveFile`
  (`0xFFBBC80C`).  It removes the catalog entry but is the non-freeing
  variant; it likely leaves clusters allocated.
- `FC_RemoveFileWithFreeCluster(handle, arg1, arg2)` at `0xFFBB5898`,
  wrapper around `_FC_RemoveFileWithFreeCluster` (`0xFFBBCF0C`).  This is the
  variant Canon's erase path uses; it frees the clusters.  The first test
  passes `arg1 = arg2 = 0`.

The test build adds two File Manager actions:

```text
FC remove test   -> FC_RemoveFile(handle)
FC delete test   -> FC_RemoveFileWithFreeCluster(handle, 0, 0)
```

Both log the return code and `get_free_space_32k()` before/after.  Expected:

- `FC remove`: Playback entry gone, free space unchanged (cluster leak).
- `FC delete`: Playback entry gone, free space increased.

If `FC delete` works, it becomes the production DCF delete; the rescan path
is removed.  If it returns an error, the next step is to inspect the
`fmRemoveFile` call site for the expected callback/context arguments, or to
ship the DCIM guardrail.

### 6A.8 Third hardware result: per-type deletion and byFileType

Both direct FC calls removed the Playback entry.  However, deleting the JPG
of a RAW+JPG shot also deleted the CR2:

```text
[FC] _FC_RemoveFile (2, 100, 9656, 0)
[FC] ctgFileRemove (B:/DCIM/100CANON/IMG_9656.CR2)
[CFS] catFsDelete (/DCIM/100CANON/IMG_9656.CR2)
[FC] ctgFileDelete (DCF = 9656) in 100CANON
```

The handle had low 4 bits = 0.  In the delete backend (`0xFFBD9DF0`) that
field is `byFileType`:

```text
if byFileType == 0:
    use all type flags of the file object   -> delete JPG + CR2
else:
    mask = file_type_flags & (1 << byFileType)
```

So `0` means the whole shot, which is also what Canon's playback erase does.
The CR2 test did nothing because the test action only accepted `.JPG`; the
"Use ..." status was this module's guard, not a firmware error.

### 6A.9 Fourth hardware result: object class is 1; byFileType 1 is CR2

The per-type test used:

```text
JPG handle: object type 1, low bits 1
CR2 handle: object type 2, low bits 2
```

Results:

- selecting a JPG and running the JPG action deleted the **CR2**;
- selecting a CR2 and running the CR2 action failed with `0x82110019`;
- the shot action worked with a JPG selected but failed with a CR2 selected.

`0x82110019` is the FC protected/invalid-object code.  The high type bits are
the **object class**, not the file extension: a file object is class 1 for
both JPG and CR2.  Class 2 is invalid, which is why every CR2 test using type
2 failed.

The observed mapping is:

```text
byFileType 0  -> all types (JPG + CR2)
byFileType 1  -> CR2
byFileType 2  -> JPG (to verify in the next build)
```

The next test build therefore uses object class 1 for both files:

```text
JPG only     type 1, byFileType 2  -> 0x91925AD2
CR2 only     type 1, byFileType 1  -> 0x91925AD1
whole shot   type 1, byFileType 0  -> 0x91925AD0
```

and keeps the File Manager actions:

```text
FC delete JPG test
FC delete CR2 test
FC delete shot test
```

Expected on a scratch RAW+JPG pair:

- JPG test: JPG gone, CR2 remains.
- CR2 test: CR2 gone, JPG remains.
- shot test: both gone, from either selection.

If the JPG test still removes the CR2, byFileType 2 is not JPG and the next
step is to inspect the file object type flags or try the next value.

Production `Delete` will use `FC_RemoveFileWithFreeCluster(handle, 0, 0)`
with object class 1 and the low bits set to the selected file's type.
Selecting both files deletes each type separately.  `FC_ReScanFile` is not
used.

### 6A.10 Final hardware result and production behavior

The final per-type test was successful:

```text
JPG:  handle=0x91925c02 type=1 by=2
      ctgFileRemove (IMG_9664.JPG)
      ctgFileRemove FreeCluster(...)
      -> CR2 remains

CR2:  handle=0x91925c01 type=1 by=1
      ctgFileRemove (IMG_9664.CR2)
      ctgFileRemove FreeCluster(...)
      -> JPG remains

Shot: handle=0x91925c10 type=1 by=0
      ctgFileRemove CR2 + JPG
      ctgFileRemove FreeCluster(...)
      -> both gone
```

There is no `ctgFileAdd` and no rescan, so the catalog entries stay deleted.

Production behavior on the 450D:

- Normal `Delete` on a DCF JPG/CR2 uses
  `FC_RemoveFileWithFreeCluster(handle, 0, 0)` with object class 1 and
  `byFileType` 2 for JPG or 1 for CR2.
- Multiple selected files are deleted one type at a time.
- Non-DCIM paths keep the original `FIO_RemoveFile()`.
- An unsupported DCF type is refused with "use Playback erase".
- If an FC delete fails, no `FIO_RemoveFile()` fallback is attempted; the
  module enables the DCF guard and asks for a reboot.
- `Move` from or into a DCF folder is refused; `Copy` into a DCF folder is
  refused.  `Copy` out of DCIM is allowed.
- `FC_ReScanFile` and `FC_RemoveFile` are no longer used by production code.

### 6A.11 450D gate

All of the above is compiled only with `CONFIG_450D`:

- `file_man.c` wraps the FC helpers, guards and DCF branches in
  `#ifdef CONFIG_450D`; the `#else` branches are the original
  `FIO_RemoveFile()` / `FIO_MoveFile()` code.
- `file_man.h` declares the FC symbol only under `CONFIG_450D`.
- `modules/file_man/Makefile` adds `-DCONFIG_450D` only when
  `PLATFORM_INC` contains `450D.110`:

  ```make
  ifneq ($(findstring 450D.110,$(PLATFORM_INC)),)
  CFLAGS += -DCONFIG_450D -DFILEMAN_DCIM_GUARD_DEFAULT=$(FILEMAN_DCIM_GUARD)
  endif
  ```

- The `FC_*` stubs exist only in `platform/450D.110/stubs.S`.
- A build without `CONFIG_450D` was compiled to verify that it has no FC
  dependencies and keeps the original code path.
- The diagnostic File Manager actions (`FC rescan test`, `FC remove test`,
  `FC delete JPG/CR2/shot test`) were removed from production.

If the DCIM guard is not wanted, the previous option was to remove or hide
the `Delete` action on the 450D entirely, and to treat `Move` as unsafe as
well.  This is the lowest-risk change but loses non-DCIM cleanup.

### 6A.12 File Manager list refresh after delete

The Delete action already rescanned the folder: `gPath` is the file path while
the per-file action menu is open, so `BrowseUp()` strips the filename and
calls `ScanDir()` on the same directory.  However, Canon's directory read can
still return the just-deleted file for a short while (the same lag seen in
6A.6), so the rebuilt list contained the deleted entry and
`restore_menu_selection()` selected it again.  The list only became correct
after leaving the folder and entering it again.

The file manager now:

- records the full paths that were actually deleted (`err == 0`) in
  `fileman_hide_paths[]`;
- makes `ScanDir()` skip those paths for the one rescan that follows the
  delete, then clears the list;
- selects the next remaining file instead of the deleted name
  (`fileman_select_file_after()`).

This applies to DCF files (FC delete) and non-DCIM files
(`FIO_RemoveFile()`).  A failed delete is not hidden, so the entry stays
visible alongside the error message.

### 6A.13 Module-written files in DCIM and readable error text

The pano module writes `P2ST####.JPG` / `.BMP` next to its source frames.
Those files bypass Canon's capture pipeline, so the FC catalog only knows them
after a later directory rescan (which is why some panos appear in Playback and
others do not).  Deleting a fresh one failed with `0x82110019` and armed the
DCF guard, blocking all later DCF deletes.

`file_man` now:

- treats `0x82110019` as "not in the catalog" and falls back to
  `FIO_RemoveFile()` without arming the guard; a file that is not in the
  catalog cannot leave a stale Playback entry;
- routes only `.JPG/.JPEG/.CR2` in DCIM through FC; `.BMP` and other
  extensions go to FIO because Canon never catalogs them;
- skips the FC path when another file in the folder has the same DCF number
  and a different stem (`P2ST0001.JPG` vs `IMG_0001.JPG`), because the
  catalog is keyed by number and the handle could resolve to the other file;
  a RAW+JPG pair is the same stem and is not affected;
- shows readable status strings (`Delete failed: card index busy; reboot
  before Playback`) instead of the raw error code; the numeric code is still
  written to the Canon log for diagnosis.

Pano is moving its output out of DCIM; the above stays as a safety net for
files already on the card and for other modules.

## 8. Interim warning only

Keeping Delete and showing "card cache is stale, reboot/eject before
Playback erase" does not prevent the crash if the user ignores it.  This is
not recommended as the final state.

---

## 9. Test plan

1. Fresh card or card reinserted/power-cycled before the test.
2. Normal `Delete` from File Manager:
   - JPG only from a RAW+JPG pair;
   - CR2 only from a RAW+JPG pair;
   - both selected;
   - multiple selected JPGs;
   - newest and middle image.
   In every case the deleted entry must disappear immediately from the list
   (also outside DCIM), and the cursor must move to the next file; no ghost
   entry may remain to be deleted twice.
3. Enter Playback: no deleted entry should be present, and Canon erase of
   the remaining files must succeed repeatedly.
4. Verify non-DCIM deletes still work:
   - `ML/LOGS/*`;
   - a timelapse output folder outside `DCIM`;
   - a scratch folder on the card.
5. Verify Copy out of DCIM works.
6. Verify Copy into DCIM is refused.
7. Verify `Move`:
   - source outside DCIM and destination outside DCIM: allowed;
   - source inside DCIM: refused;
   - destination inside DCIM: refused.
8. Force an FC failure (if possible) and confirm the guard message and that
   further DCF deletes are disabled until reboot.

---

## 10. Resolved / remaining

Resolved:

- The deleted image was removed through the ML File Manager; raw FIO deletes
  do not appear in Canon's `FM` log.
- Direct FC delete by packed handle is the correct fix.
- Object class is 1 for both JPG and CR2; `byFileType` is 2 for JPG, 1 for
  CR2 and 0 for the whole shot.
- The production path is 450D-gated and does not change the original
  `file_man` behavior on other platforms.

Remaining:

- `tl_video`'s "Delete stills" still uses `FIO_RemoveFile()` and can create
  the same stale Playback entries.  It should either use the packed-handle FC
  delete or keep deletion off and warn.
- Move from DCIM remains blocked in `file_man`; a later change could use
  `FIO_CopyFile()` followed by the type-specific FC delete.
