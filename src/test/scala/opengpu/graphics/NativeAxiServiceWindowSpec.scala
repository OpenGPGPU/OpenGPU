package opengpu.graphics

import org.scalatest.flatspec.AnyFlatSpec

class NativeAxiServiceWindowSpec extends AnyFlatSpec {
  it should "count accepted data beats across window boundaries and keep read and write peaks separate" in {
    val window = new NativeAxiServiceWindow
    var reads = 0L
    var writes = 0L
    for (cycle <- 0 until 170) {
      if (cycle >= 39 && cycle < 103) reads += 1
      if (cycle % 3 == 0) writes += 1
      window.observe(reads, writes)
    }
    assert(window.peakReads == 64 && window.peakWrites == 22 && window.cycles == 170)
    assertThrows[IllegalArgumentException](window.observe(reads + 2, writes))
    assertThrows[IllegalArgumentException](window.observe(reads, writes - 1))
  }
}
