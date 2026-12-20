package opengpu.graphics

import opengpu.testutil.GraphicsTestResolution
import org.scalatest.DoNotDiscover

/** Rolling 64-clock peaks from cumulative accepted data beats. Reads and writes have separate AXI channels. */
private[graphics] final class NativeAxiServiceWindow {
  val width = 64
  private val previousReads = Array.fill(width)(0L)
  private val previousWrites = Array.fill(width)(0L)
  var cycles = 0L
  var peakReads = 0L
  var peakWrites = 0L
  def observe(reads: Long, writes: Long): Unit = {
    val slot = (cycles % width).toInt
    val last = (slot + width - 1) % width
    require(reads >= previousReads(last) && reads <= previousReads(last) + 1)
    require(writes >= previousWrites(last) && writes <= previousWrites(last) + 1)
    peakReads = math.max(peakReads, reads - previousReads(slot))
    peakWrites = math.max(peakWrites, writes - previousWrites(slot))
    previousReads(slot) = reads
    previousWrites(slot) = writes
    cycles += 1
  }
}

/** The two hosts run identical draws with two tile engines and one texture cluster per CU. Keep the physical
  * 256-bit master, L2, payload capacity and response delays fixed. Run each host in a fresh JVM.
  */
@DoNotDiscover
class NativeCuScalingQualification extends NativeFourEngineDefaultHostAxiSpec {
  override protected def nativeComputeUnits: Int = QualifyNativeCuScaling.cus
  override protected def nativeEngines: Int = 2 * nativeComputeUnits
  override protected def cusPerTextureCluster: Int = 1
  override protected def payloadModes: Seq[Boolean] = Seq(true)
  override protected def frameWidth: Int = GraphicsTestResolution.width.min(32)
  override protected def frameHeight: Int = GraphicsTestResolution.height.min(32)
}

object QualifyNativeCuScaling {
  lazy val cus: Int = sys.props("opengpu.nativeScalingCUs").toInt
  def main(args: Array[String]): Unit = {
    require(args.length == 2 && args(0) == "--reports")
    require(!GraphicsTestResolution.productQualification && (cus == 1 || cus == 2))
    require(GraphicsTestResolution.width >= 32 && GraphicsTestResolution.height >= 32)
    val suite = classOf[NativeCuScalingQualification].getName
    require(org.scalatest.tools.Runner.run(Array("-s", suite, "-oD", "-u", args(1))))
    val report = scala.xml.XML.loadFile(new java.io.File(args(1), s"TEST-$suite.xml"))
    val cases = report \ "testcase"
    require((report \ "@tests").text == "1" && cases.size == 1)
    require(cases.map(c => (c \ "@name").text).toSet == new NativeCuScalingQualification().testNames.toSet)
    require(Seq("errors", "failures", "skipped").forall(a => report.attribute(a).forall(_.text == "0")))
    require(Seq("failure", "error", "skipped").forall(n => (report \\ n).isEmpty))
  }
}
