package com.nxdump

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.os.StatFs
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.nxdump.core.Analyzer
import com.nxdump.core.Dumper
import com.nxdump.core.FileTree
import com.nxdump.core.Nup
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.IOException
import java.io.File
import java.io.FileOutputStream
import java.util.LinkedHashMap

enum class Screen { LIBRARY, SETTINGS }

class AppViewModel(app: Application) : AndroidViewModel(app) {
    private val ctx: Application get() = getApplication()
    val prefs = Prefs(app)

    var setupDone by mutableStateOf(prefs.setupDone); private set
    var screen by mutableStateOf(Screen.LIBRARY)
    var keysSummary by mutableStateOf<String?>(null); private set
    var titleKeyCount by mutableIntStateOf(0); private set
    var gamesName by mutableStateOf<String?>(null); private set
    var outputName by mutableStateOf<String?>(null); private set
    var extraCount by mutableIntStateOf(0); private set
    var folderCount by mutableIntStateOf(0); private set
    val maxJobs = Prefs.maxJobs
    var jobs by mutableIntStateOf(prefs.jobs); private set

    var games by mutableStateOf<List<Game>>(emptyList()); private set
    var problems by mutableStateOf<List<Entry>>(emptyList()); private set
    var scanning by mutableStateOf(false); private set
    var scanDone by mutableIntStateOf(0); private set
    var scanTotal by mutableIntStateOf(0); private set
    var message by mutableStateOf<String?>(null)
    var explorerRoot by mutableStateOf<FileTree.Node?>(null); private set
    var explorerLoading by mutableStateOf(false); private set
    var explorerError by mutableStateOf<String?>(null); private set
    var explorerCpkArchives by mutableStateOf<Map<String, String>>(emptyMap()); private set
    private val explorerCpkFiles = ArrayList<File>()

    private fun clearExplorerCpkFiles() {
        explorerCpkFiles.forEach { try { it.delete() } catch (_: Exception) { } }
        explorerCpkFiles.clear()
        explorerCpkArchives = emptyMap()
    }

    private var scanJob: Job? = null
    private var explorerJob: Job? = null

    init {
        refreshState()
        if (setupDone) rescan()
    }

    private fun refreshState() {
        val keys = KeyStore.load(ctx)
        keysSummary = keys?.let { KeyStore.summary(it) }
        titleKeyCount = keys?.titleKeyCount() ?: 0
        gamesName = prefs.gamesTree?.let { Library.treeName(ctx, it) ?: "Selected folder" }
        outputName = prefs.outputTree?.let { Library.treeName(ctx, it) ?: "Selected folder" }
        extraCount = prefs.extraFiles.size
        folderCount = prefs.extraTrees.size
    }

    fun changeJobs(v: Int) { jobs = v.coerceIn(1, maxJobs); prefs.jobs = jobs }

    fun importKeys(uri: Uri, title: Boolean) {
        viewModelScope.launch(Dispatchers.IO) {
            val err = KeyStore.import(ctx, uri, title)
            message = err ?: if (title) "title.keys imported" else "prod.keys imported"
            refreshState()
            if (err == null) {
                Library.clearCache(ctx)
                if (setupDone) rescan()
            }
        }
    }

    private fun persist(uri: Uri, write: Boolean) {
        val flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or if (write) Intent.FLAG_GRANT_WRITE_URI_PERMISSION else 0
        try { ctx.contentResolver.takePersistableUriPermission(uri, flags) } catch (e: Exception) { }
    }

    fun setGamesFolder(uri: Uri) {
        persist(uri, false)
        prefs.gamesTree = uri.toString()
        refreshState()
        if (setupDone) rescan()
    }

    fun setOutputFolder(uri: Uri) {
        persist(uri, true)
        prefs.outputTree = uri.toString()
        refreshState()
    }

    fun clearGamesFolder() { prefs.gamesTree = null; refreshState(); rescan() }

    fun addFile(uri: Uri) {
        persist(uri, false)
        prefs.extraFiles = prefs.extraFiles + uri.toString()
        refreshState()
        rescan()
    }

    fun clearExtraFiles() { prefs.extraFiles = emptySet(); refreshState(); rescan() }

    /** A folder with a game and its updates / DLC anywhere inside it (subfolders of any depth up to Library.MAX_DEPTH). */
    fun addFolder(uri: Uri) {
        persist(uri, false)
        prefs.extraTrees = prefs.extraTrees + uri.toString()
        refreshState()
        message = "Searching ${Library.treeName(ctx, uri.toString()) ?: "the folder"} and its subfolders\u2026"
        rescan()
    }

    fun clearFolders() { prefs.extraTrees = emptySet(); refreshState(); rescan() }

    fun finishSetup() {
        prefs.setupDone = true
        setupDone = true
        rescan()
    }

    fun rescan(force: Boolean = false) {
        val keys = KeyStore.load(ctx)  // (null: NUP files are still listed)
        scanJob?.cancel()
        scanJob = viewModelScope.launch(Dispatchers.IO) {
            scanning = true; scanDone = 0; scanTotal = 0
            try {
                val files = ArrayList<LibFile>()
                prefs.gamesTree?.let { files += Library.listTree(ctx, Uri.parse(it)) }
                prefs.extraTrees.forEach { files += Library.listTree(ctx, Uri.parse(it)) }
                prefs.extraFiles.forEach { u -> Library.stat(ctx, Uri.parse(u))?.let { files += it } }
                val cache = if (force) emptyList() else Library.loadCache(ctx)
                val entries = Library.scan(ctx, files.distinctBy { it.uri }, keys, cache, { !isActive }) { d, t ->
                    scanDone = d; scanTotal = t
                }
                if (isActive) {
                    Library.saveCache(ctx, entries)
                    val g = Library.group(entries)
                    games = g
                    problems = entries.filter { it.kind < 0 || it.error != null }.distinctBy { it.uri } +
                        Library.orphans(entries, g)
                }
            } catch (e: Exception) {
                if (e !is CancellationException) message = "Scan failed: ${e.message}"
            } finally {
                scanning = false
            }
        }
    }

    /** Reads the merged base/update file index without extracting file contents. */
    fun loadExplorer(game: Game, update: Entry?) {
        explorerJob?.cancel()
        clearExplorerCpkFiles()
        explorerRoot = null
        explorerError = null
        explorerLoading = true
        explorerJob = viewModelScope.launch(Dispatchers.IO) {
            val containers = LinkedHashMap<String, com.nxdump.core.Container>()
            val nups = LinkedHashMap<String, NupFile>()
            try {
                val keys = KeyStore.load(ctx)
                val files = if (game.base.isNup) {
                    fun nup(uri: String, name: String): Nup =
                        nups.getOrPut(uri) { openNup(ctx, Uri.parse(uri), name) }.nup
                    val base = nup(game.base.uri, game.base.fileName).packages
                        .firstOrNull { it.kind == Nup.KIND_BASE && Analyzer.appIdOf(it.titleId) == game.appId }
                        ?: throw IOException("Base game package is no longer available")
                    val patch = update?.let { entry ->
                        nup(entry.uri, entry.fileName).packages
                            .filter { it.kind == Nup.KIND_UPDATE && Analyzer.appIdOf(it.titleId) == game.appId }
                            .firstOrNull { it.version == entry.version }
                            ?: throw IOException("Selected update package is no longer available")
                    }
                    Dumper.list(null, null, Dumper.NupGame(base, patch), game.appId, true, true, keys)
                } else {
                    fun container(uri: String, name: String): com.nxdump.core.Container =
                        containers.getOrPut(uri) { openContainer(ctx, Uri.parse(uri), name) }
                    val base = container(game.base.uri, game.base.fileName)
                    val patch = update?.let { container(it.uri, it.fileName) }
                    Dumper.list(base, patch, null, game.appId, true, true, keys)
                }
                if (isActive) {
                    val visibleFiles = ArrayList<FileTree.FileEntry>(files.size)
                    val archiveMap = LinkedHashMap<String, String>()
                    files.forEach { entry ->
                        if (!entry.path.endsWith(".cpk", ignoreCase = true) || entry.source == null) {
                            visibleFiles.add(entry)
                        } else {
                            var temp: File? = null
                            try {
                                if (entry.size > StatFs(ctx.cacheDir.path).availableBytes)
                                    throw IOException("Not enough free cache space to inspect ${entry.path}")
                                temp = File.createTempFile("nxdump-explorer-", ".cpk", ctx.cacheDir)
                                FileOutputStream(temp).use { output ->
                                    val buffer = ByteArray(1024 * 1024)
                                    var position = 0L
                                    while (position < entry.size) {
                                        val count = minOf(buffer.size.toLong(), entry.size - position).toInt()
                                        entry.source.read(entry.offset + position, buffer, 0, count)
                                        output.write(buffer, 0, count)
                                        position += count
                                    }
                                }
                                val archive = CpkToolkit.listLocal(temp)
                                archive.files.forEach { item ->
                                    visibleFiles.add(FileTree.FileEntry(entry.path + "/" + item.path, item.size))
                                }
                                if (archive.files.isNotEmpty()) {
                                    explorerCpkFiles.add(temp)
                                    archiveMap[entry.path] = temp.absolutePath
                                    temp = null
                                } else {
                                    visibleFiles.add(entry)
                                }
                            } catch (_: Exception) {
                                visibleFiles.add(entry)
                            } finally {
                                temp?.delete()
                            }
                        }
                    }
                    explorerCpkArchives = archiveMap
                    explorerRoot = FileTree.build(visibleFiles)
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                if (isActive) explorerError = e.message ?: "Unable to read game contents"
            } finally {
                containers.values.forEach { try { it.close() } catch (_: Exception) { } }
                nups.values.forEach { try { it.close() } catch (_: Exception) { } }
                if (isActive) explorerLoading = false
            }
        }
    }

    fun closeExplorer() {
        explorerJob?.cancel()
        clearExplorerCpkFiles()
        explorerRoot = null
        explorerError = null
        explorerLoading = false
    }

    fun extract(
        game: Game, exefs: Boolean, romfs: Boolean, update: Entry?,
        dlc: List<Entry> = emptyList(), selectedPaths: List<String> = emptyList(),
    ) {
        val cpkArchives = explorerCpkArchives
        explorerCpkFiles.clear() // ownership transfers to the extraction service
        explorerCpkArchives = emptyMap()
        Extractor.start(
            ctx,
            Request(
                game.appId, game.base.name, game.base.uri, game.base.fileName,
                update?.uri, update?.fileName, exefs, romfs,
                dlc.map { DlcRef(it.uri, it.fileName, it.titleId) },
                jobs, update?.version, selectedPaths, cpkArchives,
            ),
        )
    }
}
