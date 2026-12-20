package opengpu.system

import opengpu.config.GpuConfig
import opengpu.testutil.GraphicsTestResolution
import org.scalatest.{BeforeAndAfterAll, DoNotDiscover}
import scala.collection.mutable

/** Compare the same long fragment program with four fixed workers. The existing four-CU gate is independent. */
@DoNotDiscover
class TwoCuShaderScalingQualification
    extends WideSharedGraphicsChecks(
      axiBytes = 64,
      cuCounts = Seq(1, 2),
      coalesce = true,
      side = GraphicsTestResolution.width.min(GraphicsTestResolution.height).min(64),
      aluIterations = 64,
      omInflight = 64,
      omLocality = true,
      fragmentBatchLimit = 0,
      bufferCommandReads = true,
      fragmentWorkerCount = 4,
      runtimeShader = true,
      enableFpuBackend = true,
      vertCore = true,
      gpuConfig = Some(GpuConfig())
    )
    with BeforeAndAfterAll {
  require(!GraphicsTestResolution.productQualification)
  override val invokeBeforeAllAndAfterAllEvenIfNoTestsAreExpected = true
  private val checked = mutable.Map.empty[Int, (BigInt, String)]

  override protected def recordScalingResult(cus: Int, workers: Int, cycles: BigInt, invariant: String): Unit =
    checked.synchronized {
      require(workers == 4 && cycles > 0 && !checked.contains(cus))
      checked(cus) = cycles -> invariant
    }

  override protected def afterAll(): Unit = try {
    val measurements = checked.synchronized(checked.toMap)
    require(measurements.keySet == Set(1, 2), "both CU configurations must pass all pixel, depth and guard checks")
    val (single, first) = measurements(1)
    val (dual, second) = measurements(2)
    require(first == second, "shader, draw or fixed resource configuration changed between runs")
    val ratio = BigDecimal(single) / BigDecimal(dual)
    println(s"TWO_CU_SHADER_SCALING workers=4 lanes=16 warps=8 batch=128 single=$single dual=$dual speedup=$ratio")
  } finally super.afterAll()
}

object QualifyTwoCuShaderScaling {
  def main(args: Array[String]): Unit = {
    require(args.length == 2 && args(0) == "--reports")
    val suite = classOf[TwoCuShaderScalingQualification].getName
    require(org.scalatest.tools.Runner.run(Array("-s", suite, "-oD", "-u", args(1))))
    val report = scala.xml.XML.loadFile(new java.io.File(args(1), s"TEST-$suite.xml"))
    val cases = report \ "testcase"
    require((report \ "@tests").text == "2" && cases.size == 2)
    require(cases.map(c => (c \ "@name").text).toSet == new TwoCuShaderScalingQualification().testNames.toSet)
    require(Seq("errors", "failures", "skipped").forall(a => report.attribute(a).forall(_.text == "0")))
    require(Seq("failure", "error", "skipped").forall(n => (report \\ n).isEmpty))
  }
}
