#include "nrf24l01.h"
#include "spi.h"
#include "systick.h"
#include "pair_freq.h"
#include "oled.h"
#include "usart1.h"
#include "sendpacket.h"
#include <stddef.h>

extern Pair pair;
/* 与系统时基共用 DWT，只使能，不清零。 */
#define NRF_DWT_CTRL (*((volatile uint32_t *)0xE0001000UL))

//初始化24L01的IO口
void NRF24L01_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    NRF_DWT_CTRL |= 1UL; /* Enable without resetting another user's counter. */
    //CE    
    RCC_APB2PeriphClockCmd(RCC_NRF24L01_CE | RCC_NRF24L01_CSN | RCC_NRF24L01_IRQ, ENABLE);            //使能GPIO的时钟
    GPIO_InitStructure.GPIO_Pin = NRF24L01_CE;                  //NRF24L01 模块片选信号
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;            //推挽输出
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_10MHz;
    GPIO_Init(GPIO_NRF24L01_CE, &GPIO_InitStructure);
    //CSN
    GPIO_InitStructure.GPIO_Pin = NRF24L01_CSN;      
    GPIO_Init(GPIO_NRF24L01_CSN, &GPIO_InitStructure);
    Set_NRF24L01_CE();                                          //初始化时先拉高
    Set_NRF24L01_CSN();                                         //初始化时先拉高
    //IRQ 
    GPIO_InitStructure.GPIO_Pin = NRF24L01_IRQ;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU  ;             //上拉输入，NRF正常无时间->上拉（芯片也输出高，一致）
    GPIO_Init(GPIO_NRF24L01_IRQ, &GPIO_InitStructure);
    Clr_NRF24L01_CE(); 	                                        //使能24L01
    Set_NRF24L01_CSN();                                         //SPI片选取消	 
}
//上电检测NRF24L01是否在位
//写5个数据然后再读回来进行比较，相同时返回值:0，表示在位;否则返回1，表示不在位	
uint8_t NRF24L01_Check(void)
{
	uint8_t buf[5]={0xA5,0xA5,0xA5,0xA5,0xA5};
	uint8_t buf1[5];
	uint8_t i,ret; 
	ret=NRF24L01_Write_Buf(SPI_WRITE_REG+TX_ADDR,buf,5);            //写入5个字节的地址.
	if (ret == NRF24L01_ERR)         // SPI 写失败
        return 1;            // 认为 NRF24L01 不在位
	ret=NRF24L01_Read_Buf(TX_ADDR,buf1,5);                          //读出写入的地址 
	if(ret==NRF24L01_ERR)
		return 1;
	for(i=0;i<5;i++)
	{
	    if(buf1[i]!=0xA5)
		{
		    break;					   
		}
	}
	if(i!=5)
        return 1;                                               //NRF24L01不在位	
	return 0;		                                            //NRF24L01在位
}	 	 

//通过SPI写寄存器，regaddr(高3位指令+低5位寄存器地址)
uint8_t NRF24L01_Write_Reg(uint8_t regaddr,uint8_t data)
{
    uint8_t status;
    uint8_t rx_data;
	uint8_t ret;
    Clr_NRF24L01_CSN();    //使能SPI传输
                                                                
    ret=SPI1_RW(regaddr,&status);  //
    if(ret!=0)
	{
		Set_NRF24L01_CSN();
		return NRF24L01_ERR;
	}
	ret=SPI1_RW(data,&rx_data);  //写入寄存器的值	                                                            
    if(ret!=0)
	{
		Set_NRF24L01_CSN();
		return NRF24L01_ERR;
	}
	Set_NRF24L01_CSN();  //禁止SPI传输                                                                
    return status;       //返回状态值
}
//读取SPI寄存器值 ，regaddr:要读的寄存器
uint8_t NRF24L01_Read_Reg(uint8_t regaddr)
{
	uint8_t reg_val,Status,ret;
 	Clr_NRF24L01_CSN();                                         //使能SPI传输	                                                           
  	ret=SPI1_RW(regaddr,&Status);                                           //发送寄存器号
  	if(ret!=0){
		Set_NRF24L01_CSN();
		return NRF24L01_ERR;
	}
	ret=SPI1_RW(0XFF,&reg_val);                                      //读取寄存器内容                                                                
  	if(ret!=0)
	{
		Set_NRF24L01_CSN();
		return NRF24L01_ERR;
	} 
	Set_NRF24L01_CSN();
  	return reg_val;                                            //返回状态值
}	
//在指定位置读出指定长度的数据
//*pBuf:数据指针
//返回值,此次读到的状态寄存器值 
uint8_t NRF24L01_Read_Buf(uint8_t regcmd,uint8_t *pBuf,uint8_t datalen)
{
	uint8_t status=NRF24L01_ERR;
  	uint8_t ok=1;
	//如果数组为空，但是数据长度不为0，则返回错误
	if ((pBuf == NULL) && (datalen != 0U)) 
	{
		return NRF24L01_ERR;
	}
	
	Clr_NRF24L01_CSN();                                         //使能SPI传输                                                                
  	if(SPI1_RW(regcmd,&status)!=0)                                    //发送寄存器值(位置),并读取状态值   	
 	{
		ok=0;
	}
	else
	{
		while(datalen>0)
		{
			if(SPI1_RW(0xFF,pBuf)!=0)
			{
				ok=0;
				break;
			}
            ++pBuf;
            --datalen;
		}
	}
	Set_NRF24L01_CSN();
	return ok?status:NRF24L01_ERR;
}

//在指定位置写指定长度的数据
//*pBuf:数据指针
//返回值,此次读到的状态寄存器值
uint8_t NRF24L01_Write_Buf(uint8_t regcmd, const uint8_t *pBuf, uint8_t datalen)
{
	uint8_t status=NRF24L01_ERR;
	uint8_t dummy;
	uint8_t ok=1;
	if((pBuf == NULL) && (datalen != 0U)) return NRF24L01_ERR;
 	Clr_NRF24L01_CSN();  //使能SPI传输 
	if(SPI1_RW(regcmd,&status)!=0)
	{
		ok=0;
	}
	else
	{
		while(datalen>0)
		{
			datalen--;
			if(SPI1_RW(*pBuf++,&dummy)!=0)
			{
				ok=0;
				break;
			}
		}
	}                                                
  	Set_NRF24L01_CSN();                                         //关闭SPI传输                                                               
  	return ok?status:NRF24L01_ERR;                                              //返回读到的状态值
}				   
/* 所有 SPI 操作只在 RadioTask 执行。清理后还要确认 IRQ 已回高，
 * 否则不能开始新事务，也不能把残留低电平当成本次发送完成。 */
uint8_t NRF24L01_AbortTx(void)
{
    uint8_t failed = 0U;
    Clr_NRF24L01_CE();
    if (NRF24L01_Write_Reg(SPI_WRITE_REG + STATUS, RX_OK | TX_OK | MAX_TX) == NRF24L01_ERR) failed = 1U;
    if (NRF24L01_Write_Buf(FLUSH_TX, NULL, 0) == NRF24L01_ERR) failed = 1U;
    if (NRF24L01_Write_Buf(FLUSH_RX, NULL, 0) == NRF24L01_ERR) failed = 1U;
    Set_NRF24L01_CSN();
    if (READ_NRF24L01_IRQ() == 0U) failed = 1U;
    return failed ? NRF24L01_ERR : 0U;
}

uint8_t NRF24L01_PrepareTx(const uint8_t *packet)
{
    if (packet == NULL || NRF24L01_AbortTx() == NRF24L01_ERR) return NRF24L01_ERR;
    if (NRF24L01_Write_Buf(WR_TX_PLOAD, packet, TX_PLOAD_WIDTH) == NRF24L01_ERR) {
        NRF24L01_AbortTx();
        return NRF24L01_ERR;
    }
    return 0U;
}

void NRF24L01_StartTx(void)
{
    Set_NRF24L01_CE();
    Delay_us(15); /* CE 脉冲至少 10 us；毫秒级等待由任务阻塞完成。 */
    Clr_NRF24L01_CE();
}

uint8_t NRF24L01_FinishTx(void)
{
    uint8_t state = NRF24L01_Read_Reg(STATUS);
    if (state == NRF24L01_ERR) return NRF24L01_ERR;
    if ((state & MAX_TX) != 0U) {
        return NRF24L01_AbortTx() == NRF24L01_ERR ? NRF24L01_ERR : MAX_TX;
    }
    if ((state & TX_OK) == 0U) {
        /* RX_DR 或干扰产生的唤醒不证明 TX 成功。清 RX 中断以允许新下降沿。 */
        if ((state & RX_OK) != 0U) {
            if (NRF24L01_Write_Buf(FLUSH_RX, NULL, 0) == NRF24L01_ERR ||
                NRF24L01_Write_Reg(SPI_WRITE_REG + STATUS, RX_OK) == NRF24L01_ERR) return NRF24L01_ERR;
        }
        return NRF24L01_PENDING;
    }
    NrfRxPacket(); /* TX_DS 与合法 ACK 载荷仍是两个独立判定。 */
    if (NRF24L01_Write_Reg(SPI_WRITE_REG + STATUS, RX_OK | TX_OK | MAX_TX) == NRF24L01_ERR ||
        READ_NRF24L01_IRQ() == 0U) {
        NrfInvalidateRx();
        return NRF24L01_ERR;
    }
    return TX_OK;
}

/* 配置当前配对参数并读回，防止缺失模块/MISO 常低被当作初始化成功。 */
uint8_t NRF24L01_TX_Mode(void)
{
    static const uint8_t settings[][2] = {
        {SETUP_AW, 0x03}, {FEATURE, 0x06}, {DYNPD, 0x01},
        {EN_AA, 0x01}, {EN_RXADDR, 0x01}, {SETUP_RETR, 0x1A},
        {RF_SETUP, 0x07}, {CONFIG, 0x0E}
    };
    uint8_t i, address[TX_ADR_WIDTH];
    Clr_NRF24L01_CE();
    for (i = 0U; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        if (NRF24L01_Write_Reg(SPI_WRITE_REG + settings[i][0], settings[i][1]) == NRF24L01_ERR) return NRF24L01_ERR;
    }
    if (NRF24L01_Write_Buf(SPI_WRITE_REG + TX_ADDR, pair.addr, TX_ADR_WIDTH) == NRF24L01_ERR ||
        NRF24L01_Write_Buf(SPI_WRITE_REG + RX_ADDR_P0, pair.addr, RX_ADR_WIDTH) == NRF24L01_ERR ||
        NRF24L01_Write_Reg(SPI_WRITE_REG + RF_CH, pair.freq_channel) == NRF24L01_ERR) return NRF24L01_ERR;
    if (NRF24L01_Read_Reg(CONFIG) != 0x0EU || NRF24L01_Read_Reg(SETUP_AW) != 0x03U ||
        NRF24L01_Read_Reg(RF_CH) != pair.freq_channel ||
        NRF24L01_Read_Buf(TX_ADDR, address, TX_ADR_WIDTH) == NRF24L01_ERR) return NRF24L01_ERR;
    for (i = 0U; i < TX_ADR_WIDTH; ++i) {
        if (address[i] != pair.addr[i]) return NRF24L01_ERR;
    }
    /* 保持待机，只有装入本次新载荷后才允许 CE 脉冲。 */
    return 0U;
}
