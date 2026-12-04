package opengpu.graphics

import chisel3._
import chisel3.util._

/** Independent internal dialect. No discovery record or public profile enables
  * it. Old version1 GXR1/GXB1 and their 0/1/2 stage interpretation are frozen.
  * ES3.2 11.1.3.5 counts (stage, texture unit), not distinct images or API IDs.
  */
object SixStageTextureResources {
  val version=2
  val rootMagic=BigInt("47585202",16);val bindingMagic=BigInt("47584202",16)
  val stages=6;val requiredUnitsPerStage=16;val privateSlots=32;val combinedUnits=96
  val discoveryAvailable=false
  def legal(r:ShaderTextureResources):Bool=(r.version===0.U && r.address===0.U) ||
    (r.version===version.U && r.address(5,0)===0.U && r.address.pad(33)+128.U<=(BigInt(1)<<32).U)
}
/** An injective API-unit -> private-slot map. Slots may be sparse, including31.
  * Four seven-bit API IDs per word leave the high four bits canonical zero.
  * Inactive slots encode zero; API unit0 remains legal when its active bit is1.
  */
class SixStageTextureMap extends Bundle {
  val activeMask=UInt(32.W);val words=Vec(8,UInt(28.W))
}
object SixStageTextureMap {
  def unit(m:SixStageTextureMap,i:Int):UInt=m.words(i/4)(7*(i%4)+6,7*(i%4))
  def legal(m:SixStageTextureMap):Bool={
    val slots=(0 until 32).map(i=>Mux(m.activeMask(i),unit(m,i)<96.U,unit(m,i)===0.U))
    val unique=for(i<-0 until 32;j<-0 until i)yield !(m.activeMask(i) && m.activeMask(j) && unit(m,i)===unit(m,j))
    (slots++unique).reduce(_ && _)
  }
  def contains(m:SixStageTextureMap,api:UInt):Bool=api<96.U &&
    (0 until 32).map(i=>m.activeMask(i) && unit(m,i)===api).reduce(_ || _)
  def slot(m:SixStageTextureMap,api:UInt):UInt=Mux1H(
    (0 until 32).map(i=>m.activeMask(i) && unit(m,i)===api), (0 until 32).map(_.U(32.W)))
}
class SixStageTextureStageResources extends Bundle {
  val resources=new ShaderTextureResources
  val bindingMap=new SixStageTextureMap
}
/** Trusted immutable task metadata: API bindings are captured once at actual
  * task acceptance. Numeric fields alone never grant an executable capability;
  * the future protected BUILD must retain the actual resource refs/VM lease.
  */
class SixStageTextureTaskResources extends Bundle {
  val identity=new GraphicsWorkIdentity
  val stage=Vec(6,new SixStageTextureStageResources)
}
object SixStageTextureTaskResources {
  def legal(s:SixStageTextureTaskResources):Bool={
    val count=s.stage.map(v=>PopCount(v.bindingMap.activeMask).pad(9)).reduce(_ +& _)
    s.stage.map{v=>SixStageTextureResources.legal(v.resources) && SixStageTextureMap.legal(v.bindingMap) &&
      Mux(v.bindingMap.activeMask.orR,v.resources.version===2.U,v.asUInt===0.U)}.reduce(_ && _) && count<=96.U
  }
}
/** Source-level admission oracle for CPU boundary checks. */
object SixStageTextureNamespace {
  def valid(units:Seq[Seq[Int]]):Boolean=units.size==6 && units.forall(s=>
    s.size<=32 && s.distinct.size==s.size && s.forall(u=>u>=0 && u<96)) && units.map(_.size).sum<=96
  def count(units:Seq[Seq[Int]]):Int={require(valid(units));units.map(_.size).sum}
}

/** Actual-task identity is independent of an optional uniform block. The
  * protected producer must source it from captured GNT/GVS/GNG metadata.
  */
class SixStageTextureTaskBinding extends Bundle {
  val workIdentity=new GraphicsWorkIdentity
  val namespace=new SixStageTextureTaskResources
}
object SixStageTextureTaskBinding {
  def legal(b:SixStageTextureTaskBinding):Bool=SixStageTextureTaskResources.legal(b.namespace) &&
    b.workIdentity.asUInt===b.namespace.identity.asUInt
}
