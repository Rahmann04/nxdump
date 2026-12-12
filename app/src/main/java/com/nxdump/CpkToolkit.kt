package com.nxdump
import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.os.StatFs
import androidx.documentfile.provider.DocumentFile
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.util.UUID
internal object CpkNative {
 init { System.loadLibrary("nxdump_cpk") }
 external fun list(path:String):String
 external fun listSource(source:com.nxdump.core.Source):String
 external fun extract(input:String,output:String)
 external fun extractSelected(input:String,output:String,entries:Array<String>)
 external fun pack(inputDir:String,output:String,compression:Boolean)
}
object CpkToolkit {
 data class FileInfo(val path:String,val size:Long,val storedSize:Long,val compressed:Boolean,val id:Long)
 data class ArchiveInfo(val count:Int,val mode:Int,val alignment:Int,val version:String,val files:List<FileInfo>)
 suspend fun list(context:Context,archive:Uri):ArchiveInfo=withContext(Dispatchers.IO){workspace(context){dir->
  val local=importUri(context.contentResolver,archive,File(dir,"input.cpk"));readLocal(local)
 }}
 fun listLocal(archive:File):ArchiveInfo = readInfo(CpkNative.list(archive.path))
 fun listSource(source:com.nxdump.core.Source):ArchiveInfo = readInfo(CpkNative.listSource(source))
 private fun readLocal(archive:File):ArchiveInfo = readInfo(CpkNative.list(archive.path))
 private fun readInfo(json:String):ArchiveInfo {
  val obj=JSONObject(json);val arr=obj.getJSONArray("files")
  val files=(0 until arr.length()).map{i->val f=arr.getJSONObject(i);FileInfo(f.getString("path"),f.getLong("size"),f.getLong("storedSize"),f.getBoolean("compressed"),f.getLong("id"))}
  return ArchiveInfo(obj.getInt("count"),obj.getInt("mode"),obj.getInt("alignment"),obj.optString("version"),files)
 }
 fun extractSelectedToSink(context:Context,archive:File,entries:List<String>,sink:com.nxdump.core.Dumper.Sink,prefix:String){
  if(entries.isEmpty())return
  workspace(context){dir->
   val output=File(dir,"selected");if(!output.mkdirs())throw IOException("Unable to create temporary extraction folder")
   CpkNative.extractSelected(archive.path,output.path,entries.distinct().toTypedArray())
   output.walkTopDown().filter{it.isFile}.forEach{file->
    val relative=file.relativeTo(output).path.replace(File.separatorChar, '/')
    val safe=relative.split('/').all{it.isNotEmpty()&&it!="."&&it!=".."}
    if(!safe)throw IOException("Unsafe extracted CPK path")
    sink.open(prefix.trimEnd('/')+"/"+relative).use{out->FileInputStream(file).use{input->input.copyTo(out,CHUNK)}}
   }
  }
 }
 suspend fun extract(context:Context,archive:Uri,destinationTree:Uri)=withContext(Dispatchers.IO){workspace(context){dir->
  val local=importUri(context.contentResolver,archive,File(dir,"input.cpk"));val output=File(dir,"extracted");if(!output.mkdirs())throw IOException("Unable to create temporary extraction folder")
  CpkNative.extract(local.path,output.path);val target=DocumentFile.fromTreeUri(context,destinationTree)?:throw IOException("Invalid destination folder")
  copyDirectoryToSaf(context.contentResolver,output,target)
 }}
 suspend fun pack(context:Context,sourceTree:Uri,destination:Uri,compression:Boolean=false)=withContext(Dispatchers.IO){workspace(context){dir->
  val source=File(dir,"source");if(!source.mkdirs())throw IOException("Unable to create temporary source folder")
  val tree=DocumentFile.fromTreeUri(context,sourceTree)?:throw IOException("Invalid source folder");copySafToDirectory(context.contentResolver,tree,source)
  if(source.walkTopDown().none{it.isFile})throw IOException("Source folder contains no files")
  val output=File(dir,"output.cpk");CpkNative.pack(source.path,output.path,compression)
  context.contentResolver.openOutputStream(destination,"w")?.use{sink->FileInputStream(output).use{it.copyTo(sink,CHUNK)}}?:throw IOException("Unable to open CPK destination")
 }}
 private inline fun <T> workspace(context:Context,block:(File)->T):T{val dir=File(context.cacheDir,"cpk-${UUID.randomUUID()}");if(!dir.mkdirs())throw IOException("Unable to create temporary CPK workspace");try{return block(dir)}finally{dir.deleteRecursively()}}
 private fun importUri(resolver:ContentResolver,uri:Uri,target:File):File{
  val size=resolver.openAssetFileDescriptor(uri,"r")?.use{it.length}?:-1L
  if(size>0&&size>StatFs(target.parentFile!!.path).availableBytes)throw IOException("Not enough free cache space for this CPK archive")
  resolver.openInputStream(uri)?.use{input->FileOutputStream(target).use{input.copyTo(it,CHUNK)}}?:throw IOException("Unable to read selected CPK file");return target
 }
 private fun copyDirectoryToSaf(resolver:ContentResolver,source:File,target:DocumentFile){source.listFiles()?.forEach{f->
  if(f.isDirectory){val d=target.findFile(f.name)?:target.createDirectory(f.name)?:throw IOException("Unable to create folder ${f.name}");copyDirectoryToSaf(resolver,f,d)}
  else{val d=target.findFile(f.name)?.takeIf{it.isFile}?:target.createFile("application/octet-stream",f.name)?:throw IOException("Unable to create ${f.name}")
   resolver.openOutputStream(d.uri,"w")?.use{o->FileInputStream(f).use{it.copyTo(o,CHUNK)}}?:throw IOException("Unable to write ${f.name}")}
 }}
 private fun copySafToDirectory(resolver:ContentResolver,source:DocumentFile,target:File){source.listFiles().forEach{item->
  val name=item.name?:throw IOException("A source item has no name")
  if(name=="."||name==".."||name.contains('/')||name.contains(92.toChar()))throw IOException("Invalid source item name")
  if(item.isDirectory){val d=File(target,name);if(!d.mkdirs()&&!d.isDirectory)throw IOException("Unable to create ${name}");copySafToDirectory(resolver,item,d)}
  else if(item.isFile){val d=File(target,name);resolver.openInputStream(item.uri)?.use{i->FileOutputStream(d).use{i.copyTo(it,CHUNK)}}?:throw IOException("Unable to read ${name}")}
 }}
 private const val CHUNK=1024*1024
}
